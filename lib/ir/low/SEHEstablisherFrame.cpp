//===- SEHEstablisherFrame.cpp - Checked Windows parent frames -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Owns the decoded prologue and protected-frame proof shared by LowIR and SSA.

#include "SEHFrameProofDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <set>
#include <string>

namespace neverd {
namespace {
// Lifetime is one immutable function query. Never retained on a LowFunc or
// shared with a later, potentially changed snapshot.
struct FrameCFG {
  std::vector<std::vector<int>> Preds;
  std::map<va_t, int> Starts;
  std::map<va_t, std::vector<size_t>> HandlerScopes;
  std::map<size_t, std::vector<int>> GuardedBlocks;
  /// The blocks that hold the prologue, in address order
  /// (lowSEHPrologueBlocks), and each block's membership.
  std::vector<int> Prologue;
  std::vector<bool> InPrologue;
};

bool touchesFunctionTemporary(const LowFunc &F, const NdVar &V) {
  if (!V.isTemp() || !V.Size)
    return false;
  if (V.Offset > std::numeric_limits<uint64_t>::max() - (V.Size - 1))
    return true;
  return llvm::any_of(F.FunctionTemporaries, [&](const auto &Range) {
    return V.Offset <= Range.Offset + (Range.Bytes - 1) &&
           Range.Offset <= V.Offset + (V.Size - 1);
  });
}

bool isWholeFunctionTemporary(const LowFunc &F, const NdVar &V) {
  return V.isTemp() &&
         llvm::any_of(F.FunctionTemporaries, [&](const auto &Range) {
           return Range.Offset == V.Offset && Range.Bytes == V.Size;
         });
}

bool chargeOperation(const LowOp &Op, size_t &WorkRemaining) {
  const size_t Cost = size_t(Op.NumInputs) + 1;
  if (Cost > WorkRemaining) {
    WorkRemaining = 0;
    return false;
  }
  WorkRemaining -= Cost;
  return true;
}

/// The constants one path through LowIR gives whole register and temporary
/// views of at most 8 bytes, to decide a conditional branch on that path. A
/// write it cannot evaluate drops every fact it overlaps. A call or an
/// intrinsic, which can change registers it does not name, drops them all
/// unless it only moves the x87 state, and an instruction-local guard's
/// effects only drop facts.
class LowPathConstants {
public:
  std::optional<uint64_t> value(const NdVar &V) const {
    if (!V.Size || V.Size > 8)
      return std::nullopt;
    if (V.isConst())
      return V.Offset & mask(V.Size);
    for (const auto &[Known, Value] : Facts)
      if (Known.Space == V.Space && Known.Offset <= V.Offset &&
          V.Size <= Known.Size &&
          V.Offset - Known.Offset <= uint64_t(Known.Size - V.Size))
        return (Value >> (8 * (V.Offset - Known.Offset))) & mask(V.Size);
    return std::nullopt;
  }

  void step(const LowOp &Op, bool Guarded) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode == NdOp::INTRINSIC && !lowIntrinsicMovesX87State(Op))) {
      Facts.clear();
      return;
    }
    if ((!Op.Output.isReg() && !Op.Output.isTemp()) || !Op.Output.Size)
      return;
    const std::optional<uint64_t> Result =
        Guarded ? std::nullopt : evaluate(Op);
    llvm::erase_if(Facts, [&](const auto &Fact) {
      const NdVar &Known = Fact.first;
      return Known.Space == Op.Output.Space &&
             Known.Offset < Op.Output.Offset + Op.Output.Size &&
             Op.Output.Offset < Known.Offset + Known.Size;
    });
    if (Result)
      Facts.emplace_back(Op.Output, *Result);
  }

  /// Keep only the facts \p Other shares. Returns whether any was dropped.
  bool meet(const LowPathConstants &Other) {
    const size_t Before = Facts.size();
    llvm::erase_if(Facts, [&](const auto &Fact) {
      return !llvm::is_contained(Other.Facts, Fact);
    });
    return Facts.size() != Before;
  }

private:
  static uint64_t mask(uint16_t Size) {
    return Size >= 8 ? ~uint64_t(0) : (uint64_t(1) << (8 * Size)) - 1;
  }

  std::optional<uint64_t> evaluate(const LowOp &Op) const {
    const uint16_t Size = Op.Output.Size;
    if (Size > 8 || !Op.NumInputs || Op.NumInputs > 2)
      return std::nullopt;
    const std::optional<uint64_t> A = value(Op.Inputs[0]);
    const std::optional<uint64_t> B =
        Op.NumInputs == 2 ? value(Op.Inputs[1]) : std::nullopt;
    if (!A || (Op.NumInputs == 2 && !B))
      return std::nullopt;
    const bool SameWidth =
        Op.NumInputs == 1 || Op.Inputs[0].Size == Op.Inputs[1].Size;
    switch (Op.Opcode) {
    case NdOp::COPY:
      if (Op.NumInputs == 1 && Op.Inputs[0].Size == Size)
        return *A;
      break;
    case NdOp::INT_ZEXT:
      if (Op.NumInputs == 1 && Op.Inputs[0].Size <= Size)
        return *A;
      break;
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      if (Op.NumInputs != 2 || !SameWidth || Op.Inputs[0].Size != Size)
        break;
      switch (Op.Opcode) {
      case NdOp::INT_AND:
        return *A & *B;
      case NdOp::INT_OR:
        return *A | *B;
      case NdOp::INT_XOR:
        return *A ^ *B;
      case NdOp::INT_ADD:
        return (*A + *B) & mask(Size);
      default:
        return (*A - *B) & mask(Size);
      }
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
      if (Op.NumInputs == 2 && SameWidth && Size == 1)
        return uint64_t((*A == *B) == (Op.Opcode == NdOp::INT_EQUAL));
      break;
    case NdOp::BOOL_NOT:
      if (Op.NumInputs == 1 && Size == 1)
        return uint64_t(*A == 0);
      break;
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
      if (Op.NumInputs != 2 || Size != 1)
        break;
      if (Op.Opcode == NdOp::BOOL_AND)
        return uint64_t(*A && *B);
      if (Op.Opcode == NdOp::BOOL_OR)
        return uint64_t(*A || *B);
      return uint64_t((*A != 0) != (*B != 0));
    default:
      break;
    }
    return std::nullopt;
  }

  std::vector<std::pair<NdVar, uint64_t>> Facts;
};

/// Run \p Block on \p Facts and return the successors it can reach: the one
/// its final guest conditional branch selects when \p Facts decide that
/// branch, and otherwise every successor.
std::vector<int> decidedLowSuccessors(const LowFunc &Low, const LowBlock &Block,
                                      LowPathConstants &Facts) {
  const auto &Boundaries = Block.InstructionBoundaries;
  for (const LowInstructionBoundary &Boundary : Boundaries) {
    const bool Guarded = hasLowInstructionControlFlag(
        Boundary.ControlFlags, LowInstructionControlFlag::InstructionGuard);
    for (uint64_t I = Boundary.FirstOp;
         I < Boundary.FirstOp + Boundary.OpCount && I < Block.Ops.size(); ++I)
      Facts.step(Block.Ops[I], Guarded);
  }
  // Without instruction boundaries no fact survives the block.
  if (Boundaries.empty())
    for (const LowOp &Op : Block.Ops)
      Facts.step(Op, /*Guarded=*/true);
  if (Boundaries.empty() || Block.Succs.size() != 2)
    return Block.Succs;
  const LowInstructionBoundary &Last = Boundaries.back();
  if (Last.Control != LowInstructionControl::Branch ||
      !hasLowInstructionControlFlag(Last.ControlFlags,
                                    LowInstructionControlFlag::Conditional) ||
      hasLowInstructionControlFlag(Last.ControlFlags,
                                   LowInstructionControlFlag::Indirect) ||
      hasLowInstructionControlFlag(
          Last.ControlFlags, LowInstructionControlFlag::InstructionGuard) ||
      Last.DelaySlot || !Last.OpCount ||
      Last.FirstOp + Last.OpCount != Block.Ops.size())
    return Block.Succs;
  const LowOp &Branch = Block.Ops.back();
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
      !Branch.Inputs[0].isConst())
    return Block.Succs;
  const va_t Target = Branch.Inputs[0].Offset;
  const std::optional<uint64_t> Taken = Facts.value(Branch.Inputs[1]);
  const int First = Block.Succs[0], Second = Block.Succs[1];
  if (!Taken || Target == Block.EndAddr || First < 0 || Second < 0 ||
      static_cast<size_t>(First) >= Low.Blocks.size() ||
      static_cast<size_t>(Second) >= Low.Blocks.size())
    return Block.Succs;
  const va_t FirstStart = Low.Blocks[First].StartAddr;
  const va_t SecondStart = Low.Blocks[Second].StartAddr;
  const va_t Want = *Taken ? Target : Block.EndAddr;
  const va_t Other = *Taken ? Block.EndAddr : Target;
  if (FirstStart == Want && SecondStart == Other)
    return {First};
  if (SecondStart == Want && FirstStart == Other)
    return {Second};
  return Block.Succs;
}

/// The blocks that hold the prologue the unwind codes describe, in address
/// order: the entry block and, while a block ends before \p PrologueEnd, the
/// block its fall-through enters. A shrink-wrapped function tests an argument
/// before it makes its frame and returns on one outcome (`cmp edx, 1; jne
/// <ret>`), which ends the entry block inside that range. No other block
/// enters a later prologue block. Whether a path that leaves the prologue
/// early still reaches a protected scope is the caller's to check.
std::optional<std::vector<int>>
lowSEHPrologueBlocks(const LowFunc &Low, va_t PrologueEnd,
                     const std::vector<std::vector<int>> &Preds) {
  std::vector<int> Blocks{0};
  while (Low.Blocks[Blocks.back()].EndAddr < PrologueEnd) {
    const LowBlock &Block = Low.Blocks[Blocks.back()];
    const auto Next = llvm::find_if(Block.Succs, [&](int S) {
      return S >= 0 && static_cast<size_t>(S) < Low.Blocks.size() &&
             Low.Blocks[S].StartAddr == Block.EndAddr;
    });
    if (Block.EndAddr <= Block.StartAddr || Next == Block.Succs.end() ||
        llvm::any_of(Preds[*Next], [&](int P) { return P != Blocks.back(); }))
      return std::nullopt;
    Blocks.push_back(*Next);
  }
  return Blocks;
}
} // namespace

std::optional<bool>
lowFunctionTemporariesAreX87ContextHandles(const LowFunc &F,
                                           size_t &WorkRemaining) {
  if (F.FunctionTemporaries.empty())
    return true;
  for (const LowBlock &Block : F.Blocks)
    for (const LowOp &Op : Block.Ops) {
      if (!chargeOperation(Op, WorkRemaining))
        return std::nullopt;
      const NdVar *Handle = x87ContextHandleOperand(Op);
      auto Admitted = [&](const NdVar &V) {
        return !touchesFunctionTemporary(F, V) ||
               (&V == Handle && isWholeFunctionTemporary(F, V));
      };
      if (!Admitted(Op.Output))
        return false;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (!Admitted(Op.Inputs[I]))
          return false;
    }
  return true;
}

std::optional<bool> lowBlockBindsFunctionTemporaries(const LowFunc &F,
                                                     const LowBlock &Block,
                                                     size_t &WorkRemaining) {
  std::set<uint64_t> Bound;
  for (const LowOp &Op : Block.Ops) {
    if (Bound.size() == F.FunctionTemporaries.size())
      break;
    if (!chargeOperation(Op, WorkRemaining))
      return std::nullopt;
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (touchesFunctionTemporary(F, Op.Inputs[I]) &&
          (!isWholeFunctionTemporary(F, Op.Inputs[I]) ||
           !Bound.count(Op.Inputs[I].Offset)))
        return false;
    if (touchesFunctionTemporary(F, Op.Output)) {
      if (!isWholeFunctionTemporary(F, Op.Output))
        return false;
      Bound.insert(Op.Output.Offset);
    }
  }
  return Bound.size() == F.FunctionTemporaries.size();
}

/// Whether operation \p Index of \p Block, in the instruction \p Boundary, is
/// the prologue's `lea fp, [rsp + FrameOffset]` (`mov fp, rsp` for a zero
/// offset).
static bool setsLowFramePointer(const LowBlock &Block,
                                const LowInstructionBoundary &Boundary,
                                size_t Index, uint64_t FrameRegister,
                                uint64_t FrameOffset,
                                const TargetRegInfo &TRI) {
  const LowOp &Op = Block.Ops[Index];
  if (Op.Opcode != NdOp::COPY || Op.Output != NdVar::reg(FrameRegister, 8) ||
      Op.NumInputs != 1)
    return false;
  const NdVar SP = NdVar::reg(TRI.StackPointer, 8);
  std::map<uint64_t, std::optional<uint64_t>> TempDisplacement;
  auto displacement = [&](const NdVar &V) -> std::optional<uint64_t> {
    if (V == SP)
      return 0;
    if (!V.isTemp() || V.Size != 8)
      return std::nullopt;
    auto It = TempDisplacement.find(V.Offset);
    return It == TempDisplacement.end() ? std::nullopt : It->second;
  };
  for (size_t I = Boundary.FirstOp; I < Index; ++I) {
    const LowOp &Def = Block.Ops[I];
    if (!Def.Output.isTemp())
      continue;
    std::optional<uint64_t> Value;
    if (Def.Output.Size == 8 && Def.Opcode == NdOp::COPY &&
        Def.NumInputs == 1) {
      Value = displacement(Def.Inputs[0]);
    } else if (Def.Output.Size == 8 &&
               (Def.Opcode == NdOp::INT_ADD || Def.Opcode == NdOp::INT_SUB) &&
               Def.NumInputs == 2 && Def.Inputs[1].isConst() &&
               Def.Inputs[1].Size == 8) {
      if (auto Base = displacement(Def.Inputs[0]))
        Value = Def.Opcode == NdOp::INT_ADD ? *Base + Def.Inputs[1].Offset
                                            : *Base - Def.Inputs[1].Offset;
    }
    TempDisplacement[Def.Output.Offset] = Value;
  }
  const std::optional<uint64_t> Displacement = displacement(Op.Inputs[0]);
  return Displacement && *Displacement == FrameOffset;
}

/// Where the x64 epilogue that ends \p Block starts, or InvalidVA: at most one
/// constant added to the stack pointer, or a displacement from the frame
/// register put there, then pops and a return.  With the program counter in
/// one the unwinder finishes it and calls no language handler, so a scope
/// whose range covers it, as a compiler lays it out between two parts of a
/// `__try`, does not guard it.
static va_t lowSEHEpilogueStart(const LowBlock &Block, uint64_t FrameRegister,
                                const TargetRegInfo &TRI) {
  const auto &Insns = Block.InstructionBoundaries;
  if (Insns.empty() || Insns.back().Control != LowInstructionControl::Return)
    return InvalidVA;
  const NdVar SP = NdVar::reg(TRI.StackPointer, 8);
  enum class Step { Pop, Release, Other };
  auto StepOf = [&](const LowInstructionBoundary &Insn) {
    bool MovesSP = false, Pops = false, FromFrame = false;
    std::set<uint64_t> Sums;
    for (size_t I = Insn.FirstOp; I < Insn.FirstOp + Insn.OpCount; ++I) {
      const LowOp &Op = Block.Ops[I];
      switch (Op.Opcode) {
      case NdOp::LOAD:
        if (Pops || Op.Output.Size != 8 || Op.NumInputs == 0 ||
            Op.Inputs[Op.NumInputs - 1] != SP)
          return Step::Other;
        Pops = true;
        break;
      case NdOp::STORE:
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::INTRINSIC:
        return Step::Other;
      default:
        break;
      }
      // The address of either form: the sum the stack pointer takes.
      const bool Sum =
          Op.Opcode == NdOp::INT_ADD && Op.Output.Size == 8 &&
          Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
          (Op.Inputs[0] == SP ||
           (FrameRegister && Op.Inputs[0] == NdVar::reg(FrameRegister, 8)));
      if (Sum) {
        FromFrame |= Op.Inputs[0] != SP;
        if (Op.Output.isTemp())
          Sums.insert(Op.Output.Offset);
      }
      if (!Op.Output.isReg() || !Op.Output.Size ||
          Op.Output.Offset >= SP.Offset + SP.Size ||
          Op.Output.Offset + Op.Output.Size <= SP.Offset)
        continue;
      if (MovesSP || Op.Output != SP ||
          !(Sum || (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                    Op.Inputs[0].isTemp() && Sums.count(Op.Inputs[0].Offset))))
        return Step::Other;
      MovesSP = true;
    }
    if (!MovesSP || (Pops && FromFrame))
      return Step::Other;
    return Pops ? Step::Pop : Step::Release;
  };
  size_t Start = Insns.size() - 1;
  while (Start > 0 && StepOf(Insns[Start - 1]) == Step::Pop)
    --Start;
  if (Start > 0 && StepOf(Insns[Start - 1]) == Step::Release)
    --Start;
  return Insns[Start].Address;
}

/// Windows resumes an in-function __except body with its establisher SP, not
/// with the entry SP used for an independent ordinary machine-code root.
/// Certify the fixed-frame case against both normalized unwind actions and the
/// decoded instructions. FrameSize is storage sizing, not this proof.  A frame
/// register leaves that SP unchanged: the unwinder restores it as a
/// nonvolatile, and it is certified only as UWOP_SET_FPREG describes it.
/// A frame-register function may also move SP after its prologue (alloca)
/// outside the protected range; its frame is then established from the
/// frame register, and the handler resumes with the SP the range holds,
/// which no protected block may write. That case has no fixed-SP seed.
static LowSEHDispatches dispatchesOf(LowSEHFrameUse Use) {
  switch (Use) {
  case LowSEHFrameUse::InvocationIdentity:
    return LowSEHDispatches::None;
  case LowSEHFrameUse::AnalysisIdentity:
    return LowSEHDispatches::Proved;
  case LowSEHFrameUse::SourceIdentity:
  case LowSEHFrameUse::SourceProjection:
    return LowSEHDispatches::Source;
  }
  llvm_unreachable("unknown SEH frame use");
}

static llvm::Expected<LowSEHEstablisherFrame>
proveInFrameCFG(const LowFunc &Low, va_t Handler, const TargetRegInfo &TRI,
                bool OrdinaryEntry, size_t &WorkRemaining,
                llvm::StringRef LocalUnwindDigest, bool CxxContinuation,
                std::optional<FrameCFG> &CachedCFG, LowSEHFrameUse Use,
                llvm::ArrayRef<LowSEHLocalUnwindExitSource> Exits = {},
                const std::set<LowOpSite> *ProbedAllocations = nullptr) {
  auto Fail = [](const std::string &Why) {
    return llvm::createStringError(llvm::errc::not_supported, Why);
  };
  auto Charge = [&](size_t Amount = 1) {
    if (Amount > WorkRemaining) {
      WorkRemaining = 0;
      return false;
    }
    WorkRemaining -= Amount;
    return true;
  };
  if (TRI.TheArch != Arch::X64 || TRI.PointerSize != 8 ||
      !Low.ExceptionMetadata ||
      (!CxxContinuation && !Low.ExceptionMetadata->SEH))
    return Fail("unsupported architecture or missing exception metadata");
  LowSEHEstablisherFrame Result;
  const ExceptionFunction &EH = *Low.ExceptionMetadata;
  auto IsCxxContinuation = [&](va_t VA) {
    return llvm::any_of(Low.CxxContinuationEntries,
                        [&](const auto &Entry) { return Entry.Target == VA; });
  };
  if (CxxContinuation && EH.Cxx &&
      !Charge(EH.Cxx->UnwindMap.size() + EH.Cxx->IPMap.size() +
              EH.Cxx->TryBlocks.size() + 1))
    return Fail("frame propagation budget exhausted");
  if (CxxContinuation &&
      (!EH.Cxx || !EH.Cxx->hasValidStateGraph() ||
       EH.Cxx->HasDynamicStackAlignment || !IsCxxContinuation(Handler)))
    return Fail("unsupported C++ continuation frame contract");
  const bool UnwindV1 =
      EH.Encoding == ExceptionEncoding::X64UnwindV1 && EH.UnwindVersion == 1;
  const bool UnwindV2 =
      EH.Encoding == ExceptionEncoding::X64UnwindV2 && EH.UnwindVersion == 2;
  const bool HasFrameRegister = EH.FrameRegister != 0;
  const uint64_t FrameRegister = x86reg::generalReg(EH.FrameRegister);
  if (EH.ParseStatus != ExceptionParseStatus::Complete ||
      (!UnwindV1 && !UnwindV2) || EH.Kind != RuntimeFunctionKind::Primary ||
      EH.ChainedPrimaryRange || EH.ChainedUnwindInfoRVA ||
      EH.PrimaryFunctionIndex || (EH.UnwindFlags & ~3u) ||
      (!HasFrameRegister && EH.FrameOffset) ||
      (HasFrameRegister && FrameRegister == TRI.StackPointer) ||
      EH.CodeRange.Begin != Low.Entry || !EH.ownsCode(Handler))
    return Fail("unsupported unwind or frame-register contract");
  if (!Low.hasCompleteLiftCoverage() || Low.Blocks.empty() ||
      Low.Blocks.front().StartAddr != Low.Entry ||
      EH.PrologueSize > EH.CodeRange.End - Low.Entry)
    return Fail("missing decoded prologue");
  if (!Charge(Low.FunctionTemporaries.size()))
    return Fail("frame propagation budget exhausted");
  const std::optional<bool> X87Handles =
      lowFunctionTemporariesAreX87ContextHandles(Low, WorkRemaining);
  if (!X87Handles)
    return Fail("frame propagation budget exhausted");
  if (!*X87Handles)
    return Fail("function temporary other than the x87 context handle");
  const va_t PrologueEnd = Low.Entry + EH.PrologueSize;

  const size_t N = Low.Blocks.size();
  if (!CachedCFG) {
    std::map<int, size_t> Positions;
    for (size_t B = 0; B < N; ++B) {
      if (!Charge())
        return Fail("frame propagation budget exhausted");
      if (Low.Blocks[B].Id != static_cast<int>(B))
        return Fail("noncanonical frame CFG block identity");
      Positions.emplace(Low.Blocks[B].Id, B);
    }
    if (!completeLowSEHFrameCFG(Low, Positions, WorkRemaining,
                                dispatchesOf(Use)))
      return Fail("incomplete decoded frame CFG");
    FrameCFG CFG;
    CFG.Preds.resize(N);
    for (size_t B = 0; B < N; ++B) {
      if (!Charge(Low.Blocks[B].Succs.size() + 1))
        return Fail("frame propagation budget exhausted");
      CFG.Starts.emplace(Low.Blocks[B].StartAddr, static_cast<int>(B));
      for (int S : Low.Blocks[B].Succs) {
        if (S < 0 || static_cast<size_t>(S) >= N)
          return Fail("invalid ordinary CFG");
        CFG.Preds[S].push_back(static_cast<int>(B));
      }
    }
    if (EH.SEH)
      for (size_t I = 0; I < EH.SEH->Scopes.size(); ++I) {
        if (!Charge())
          return Fail("frame propagation budget exhausted");
        CFG.HandlerScopes[EH.SEH->Scopes[I].HandlerVA].push_back(I);
      }
    if (CFG.Preds[0].empty()) {
      if (!Charge(N))
        return Fail("frame propagation budget exhausted");
      auto Prologue = lowSEHPrologueBlocks(Low, PrologueEnd, CFG.Preds);
      if (!Prologue)
        return Fail("nonlinear prologue is not certified");
      CFG.InPrologue.assign(N, false);
      for (int B : *Prologue)
        CFG.InPrologue[B] = true;
      CFG.Prologue = std::move(*Prologue);
    }
    CachedCFG = std::move(CFG);
  }
  if (!Charge(N + Low.CxxContinuationEntries.size() + 1))
    return Fail("frame propagation budget exhausted");
  const bool SynchronousCxx = CxxContinuation && EH.Cxx->IsSynchronous;
  std::map<int, std::set<va_t>> Calls;
  const auto &Preds = CachedCFG->Preds;
  const auto HandlerPosition = CachedCFG->Starts.find(Handler);
  const int HandlerId =
      HandlerPosition == CachedCFG->Starts.end() ? -1 : HandlerPosition->second;
  if (!Preds[0].empty())
    return Fail("ordinary control flow re-enters the prologue");
  const std::vector<int> &PrologueBlocks = CachedCFG->Prologue;
  const std::vector<bool> &InPrologue = CachedCFG->InPrologue;
  if (HandlerId <= 0)
    return Fail("handler also has an ordinary entry role");
  if (!OrdinaryEntry && !Preds[HandlerId].empty()) {
    // Which decoded blocks enter it, where the converted function has none.
    std::string From;
    for (int Pred : Preds[HandlerId])
      From += (From.empty() ? " from 0x" : ", 0x") +
              llvm::utohexstr(Low.Blocks[Pred].StartAddr);
    return Fail("handler also has an ordinary entry role (0x" +
                llvm::utohexstr(Handler) + " is entered" + From + ")");
  }

  std::map<int, std::vector<std::pair<int, int64_t>>> LocalUnwindSources;
  std::vector<std::vector<int>> LocalUnwindSuccessors(N);
  // A handler's unwind resumes on the frame its protected block runs on.
  constexpr int64_t HandlerUnwindFrame = std::numeric_limits<int64_t>::min();
  if (!CxxContinuation)
    for (const auto &Entry : Low.SEHLocalUnwindContinuations) {
      if (!Charge(N + 1))
        return Fail("frame propagation budget exhausted");
      int Target = -1, Source = -1;
      for (size_t B = 0; B < N; ++B) {
        if (Low.Blocks[B].StartAddr == Entry.Target)
          Target = static_cast<int>(B);
        if (!Charge(Low.Blocks[B].Ops.size()))
          return Fail("frame propagation budget exhausted");
        for (size_t I = 0; I < Low.Blocks[B].Ops.size(); ++I) {
          const LowOp &Op = Low.Blocks[B].Ops[I];
          if (Op.Addr == Entry.CallAddr && Op.Seq == Entry.CallSeq &&
              Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
              Op.Inputs[0].isConst() && Op.Inputs[0].Size == 8 &&
              Op.Inputs[0].Offset == Entry.Callee) {
            if (Source >= 0 || Entry.OperationDigest.empty() ||
                Entry.OperationDigest != LocalUnwindDigest)
              return Fail("stale local-unwind argument proof");
            Source = static_cast<int>(B);
          }
        }
      }
      if (Target <= 0 || Source < 0 || Entry.FrameOffset >= 0)
        return Fail("stale local-unwind continuation certificate");
      LocalUnwindSources[Target].emplace_back(Source, Entry.FrameOffset);
      LocalUnwindSuccessors[Source].push_back(Target);
    }
  // A certified exit enters its target from its call, as the evidence above
  // does from a call the runtime still makes.
  if (!CxxContinuation)
    for (const LowSEHLocalUnwindExitSource &Exit : Exits) {
      if (!Charge(N + 1))
        return Fail("frame propagation budget exhausted");
      int Target = -1, Source = -1;
      if (Exit.CallAddr == InvalidVA) {
        const auto At = CachedCFG->Starts.find(Exit.Target);
        if (At == CachedCFG->Starts.end() || At->second <= 0 || !EH.SEH)
          return Fail("stale local-unwind exit");
        for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
          if (Scope.Kind != SEHScopeKind::Finally)
            continue;
          const auto Range = getSemanticSEHGuardedRange(Scope, Arch::X64, EH);
          if (Scope.ParseStatus != ExceptionParseStatus::Complete || !Range ||
              !Charge(N))
            return Fail("stale local-unwind exit");
          for (size_t B = 0; B < N; ++B)
            if (Low.Blocks[B].StartAddr < Range->End &&
                Low.Blocks[B].EndAddr > Range->Begin) {
              LocalUnwindSources[At->second].emplace_back(static_cast<int>(B),
                                                          HandlerUnwindFrame);
              LocalUnwindSuccessors[B].push_back(At->second);
            }
        }
        continue;
      }
      for (size_t B = 0; B < N; ++B) {
        if (Low.Blocks[B].StartAddr == Exit.Target)
          Target = static_cast<int>(B);
        if (!Charge(Low.Blocks[B].Ops.size()))
          return Fail("frame propagation budget exhausted");
        if (llvm::any_of(Low.Blocks[B].Ops, [&](const LowOp &Op) {
              return Op.Addr == Exit.CallAddr && Op.Seq == Exit.CallSeq &&
                     Op.Opcode == NdOp::CALL;
            }))
          Source = static_cast<int>(B);
      }
      if (Target <= 0 || Source < 0 || Exit.FrameOffset >= 0)
        return Fail("stale local-unwind exit");
      LocalUnwindSources[Target].emplace_back(Source, Exit.FrameOffset);
      LocalUnwindSuccessors[Source].push_back(Target);
    }
  const bool IsLocalUnwindTarget = LocalUnwindSources.count(HandlerId);
  if (!CxxContinuation && Low.OrdinaryModuleAnalysisRoots.count(Handler) &&
      !IsLocalUnwindTarget)
    return Fail("handler also has an ordinary entry role");

  // Every ordinary predecessor path into a protected block participates. A
  // stack adjustment before the guarded interval matters just as much as one
  // inside it. Independent sources cannot inherit the entry prologue proof.
  // An __except body of this function is the one other source: the unwinder
  // resumes it with the SP of its own protected scope, so when its flow
  // reaches this scope, that scope joins the certificate as well.
  std::vector<bool> Relevant(N, false);
  std::vector<bool> ProtectedBlock(N, false);
  // The end of the furthest SEH guarded range each protected block overlaps.
  std::vector<va_t> GuardedEnd(N, 0);
  const auto Epilogue = [&](int B) {
    return lowSEHEpilogueStart(Low.Blocks[B],
                               HasFrameRegister ? FrameRegister : 0, TRI);
  };
  std::vector<int> Work;
  auto AddProtectedBlocks = [&](va_t ScopeHandler) -> llvm::Expected<bool> {
    const size_t Before = Work.size();
    if (!Charge())
      return Fail("frame propagation budget exhausted");
    if (CxxContinuation) {
      // CFGBuilder owns the state-to-protected-block relation. For a catch
      // nested inside another catch, follow that catch's containing try to
      // reach the parent's protected frame, rather than borrowing the nested
      // funclet's own prologue.
      const auto &Tries = EH.Cxx->TryBlocks;
      std::set<size_t> Regions;
      for (const auto &Entry : Low.CxxContinuationEntries) {
        if (!Charge())
          return Fail("frame propagation budget exhausted");
        if (Entry.Target != ScopeHandler)
          continue;
        for (size_t I = 0; I < Tries.size(); ++I) {
          if (!Charge(Tries[I].Handlers.size() + 1))
            return Fail("frame propagation budget exhausted");
          if (llvm::any_of(Tries[I].Handlers, [&](const auto &Catch) {
                return Catch.HandlerVA == Entry.SourceEntry;
              }))
            Regions.insert(I);
        }
      }
      bool Changed = true;
      while (Changed) {
        Changed = false;
        if (Tries.size() && (Regions.size() > WorkRemaining / Tries.size() ||
                             !Charge(Regions.size() * Tries.size())))
          return Fail("frame propagation budget exhausted");
        const auto Current = Regions;
        for (size_t I : Current)
          for (size_t J = 0; J < Tries.size(); ++J)
            if (Tries[I].TryLow > Tries[J].TryHigh &&
                Tries[I].CatchHigh <= Tries[J].CatchHigh)
              Changed |= Regions.insert(J).second;
      }
      for (size_t B = 0; B < N; ++B) {
        if (!Charge(Low.Blocks[B].ExceptionalSuccs.size() + 1))
          return Fail("frame propagation budget exhausted");
        bool HasEdge = false;
        for (const ExceptionalEdge &Edge : Low.Blocks[B].ExceptionalSuccs) {
          if (Edge.Kind != ExceptionalEdgeKind::CxxCatch)
            continue;
          if (!Charge(Edge.contexts().size() - 1))
            return Fail("frame propagation budget exhausted");
          if (std::none_of(Edge.contexts().begin(), Edge.contexts().end(),
                           [&](const auto &Context) {
                             return Regions.count(Context.RegionIndex);
                           }))
            continue;
          if (SynchronousCxx) {
            const auto &Insns = Low.Blocks[B].InstructionBoundaries;
            if (!Charge(Insns.size() + 1))
              return Fail("frame propagation budget exhausted");
            const auto Call = llvm::find_if(Insns, [&](const auto &Insn) {
              return Insn.Address == Edge.SourceVA &&
                     Insn.Control == LowInstructionControl::Call;
            });
            if (Call == Insns.end())
              return Fail("synchronous catch lacks a decoded throwing call");
            if (Call->Address < PrologueEnd)
              return Fail("protected call overlaps an incomplete prologue");
            Calls[static_cast<int>(B)].insert(Call->Address);
          }
          HasEdge = true;
        }
        if (HasEdge) {
          if (!SynchronousCxx && Low.Blocks[B].StartAddr < PrologueEnd &&
              Low.Blocks[B].EndAddr > Low.Entry)
            return Fail("protected scope overlaps an incomplete prologue");
          Work.push_back(static_cast<int>(B));
          ProtectedBlock[B] = true;
        }
      }
      return Work.size() != Before;
    }
    const auto Scopes = CachedCFG->HandlerScopes.find(ScopeHandler);
    if (Scopes == CachedCFG->HandlerScopes.end())
      return false;
    for (size_t Index : Scopes->second) {
      if (!Charge())
        return Fail("frame propagation budget exhausted");
      const SEHScopeRecord &Scope = EH.SEH->Scopes[Index];
      // Finally callbacks enter on their own invocation stack. Their guarded
      // parent does not establish the callback SP that ordinary edges carry.
      if (Scope.Kind == SEHScopeKind::Finally)
        return Fail("finally callback has a separate invocation frame");
      // A cold fragment can sit below the entry; only the prologue itself
      // is out of bounds.
      auto Range = getSemanticSEHGuardedRange(Scope, Arch::X64, EH);
      if (Scope.ParseStatus != ExceptionParseStatus::Complete || !Range ||
          (Range->Begin < PrologueEnd && Range->End > Low.Entry))
        return Fail("protected scope overlaps an incomplete prologue");
      auto Guarded = CachedCFG->GuardedBlocks.find(Index);
      if (Guarded == CachedCFG->GuardedBlocks.end()) {
        if (!Charge(N))
          return Fail("frame propagation budget exhausted");
        std::vector<int> Blocks;
        for (size_t B = 0; B < N; ++B)
          if (Low.Blocks[B].StartAddr < Range->End &&
              Low.Blocks[B].EndAddr > Range->Begin)
            Blocks.push_back(static_cast<int>(B));
        Guarded =
            CachedCFG->GuardedBlocks.emplace(Index, std::move(Blocks)).first;
      }
      if (!Charge(Guarded->second.size()))
        return Fail("frame propagation budget exhausted");
      for (int B : Guarded->second) {
        if (Epilogue(B) == Low.Blocks[B].StartAddr)
          continue;
        Work.push_back(B);
        ProtectedBlock[B] = true;
        GuardedEnd[B] = std::max(GuardedEnd[B], Range->End);
      }
    }
    return Work.size() != Before;
  };
  auto IsHandlerSource = [&](int B) {
    const va_t Start = Low.Blocks[B].StartAddr;
    if (CxxContinuation)
      return B != 0 && Preds[B].empty() && IsCxxContinuation(Start);
    return B != 0 && Preds[B].empty() &&
           !Low.OrdinaryModuleAnalysisRoots.count(Start) &&
           CachedCFG->HandlerScopes.count(Start);
  };
  auto Added = AddProtectedBlocks(Handler);
  if (!Added)
    return Added.takeError();
  if (!*Added && !IsLocalUnwindTarget)
    return Fail("handler has no decoded protected scope");
  if (IsLocalUnwindTarget)
    for (const auto &[Source, Offset] : LocalUnwindSources.at(HandlerId))
      Work.push_back(Source);
  // Ordinary flow into a shared handler must keep the same frame.
  if (OrdinaryEntry)
    Work.insert(Work.end(), Preds[HandlerId].begin(), Preds[HandlerId].end());
  std::vector<int> Sources{0};
  while (!Work.empty()) {
    if (!Charge())
      return Fail("frame propagation budget exhausted");
    const int B = Work.back();
    Work.pop_back();
    if (Relevant[B])
      continue;
    Relevant[B] = true;
    Work.insert(Work.end(), Preds[B].begin(), Preds[B].end());
    if (auto It = LocalUnwindSources.find(B); It != LocalUnwindSources.end())
      for (const auto &[Source, Offset] : It->second)
        Work.push_back(Source);
    const bool IsIndependentSource = B != 0 && Preds[B].empty();
    if (!Charge(1 + (IsIndependentSource && CxxContinuation
                         ? Low.CxxContinuationEntries.size()
                         : 0)))
      return Fail("frame propagation budget exhausted");
    if (IsHandlerSource(B)) {
      Sources.push_back(B);
      auto More = AddProtectedBlocks(Low.Blocks[B].StartAddr);
      if (!More)
        return More.takeError();
      if (!*More)
        return Fail("handler has no decoded protected scope");
    }
  }
  // No ordinary path brings a function temporary to a root the dispatcher
  // enters, so each such root must bind them before it reads one.
  if (!Low.FunctionTemporaries.empty()) {
    std::set<int> DispatcherRoots(std::next(Sources.begin()), Sources.end());
    DispatcherRoots.insert(HandlerId);
    for (int Root : DispatcherRoots) {
      const std::optional<bool> Binds = lowBlockBindsFunctionTemporaries(
          Low, Low.Blocks[Root], WorkRemaining);
      if (!Binds)
        return Fail("frame propagation budget exhausted");
      if (!*Binds)
        return Fail("handler reads a function temporary before binding it");
    }
  }
  std::vector<bool> Reachable(N, false);
  Work = Sources;
  // Source projection seeds only published ordinary entries. An unrelated
  // disconnected component has no entry-state contract and still refuses.
  if (Use == LowSEHFrameUse::SourceProjection)
    for (size_t B = 1; B < N; ++B) {
      if (!Charge())
        return Fail("frame propagation budget exhausted");
      if (Low.OrdinaryModuleAnalysisRoots.count(Low.Blocks[B].StartAddr))
        Work.push_back(static_cast<int>(B));
    }
  while (!Work.empty()) {
    if (!Charge())
      return Fail("frame propagation budget exhausted");
    int B = Work.back();
    Work.pop_back();
    if (Reachable[B])
      continue;
    Reachable[B] = true;
    Work.insert(Work.end(), Low.Blocks[B].Succs.begin(),
                Low.Blocks[B].Succs.end());
    Work.insert(Work.end(), LocalUnwindSuccessors[B].begin(),
                LocalUnwindSuccessors[B].end());
  }
  bool IndependentSP = false;
  for (size_t B = 0; B < N; ++B)
    if (Relevant[B] &&
        (!Reachable[B] ||
         (B != 0 &&
          Low.OrdinaryModuleAnalysisRoots.count(Low.Blocks[B].StartAddr) &&
          !LocalUnwindSources.count(static_cast<int>(B)) &&
          !(CxxContinuation && IsCxxContinuation(Low.Blocks[B].StartAddr))))) {
      if (!Reachable[B] || Use != LowSEHFrameUse::SourceProjection ||
          CxxContinuation || HasFrameRegister || IsLocalUnwindTarget)
        return Fail("protected scope has an independent ordinary entry at " +
                    std::to_string(Low.Blocks[B].StartAddr));
      IndependentSP = true;
    }
  // A source projection may retain the SP of the protected execution instead
  // of identifying it with this function's entry allocation. The prologue
  // still has to match the unwind record; no saved cell or local-unwind frame
  // argument receives a fact from this less precise coordinate.
  if (IndependentSP)
    for (int B : PrologueBlocks)
      Relevant[B] = true;
  // Every path into a protected scope runs the whole prologue. One that
  // leaves it early, as a shrink-wrapped test returns at once, reaches none.
  for (size_t I = 0; I + 1 < PrologueBlocks.size(); ++I) {
    const LowBlock &Block = Low.Blocks[PrologueBlocks[I]];
    if (!Charge(Block.Succs.size() + 1))
      return Fail("frame propagation budget exhausted");
    for (int S : Block.Succs)
      if (S != PrologueBlocks[I + 1] && Relevant[S])
        return Fail("a path into a protected scope leaves the prologue early");
  }

  for (size_t B = 0; B < N; ++B)
    if (ProtectedBlock[B])
      Result.ProtectedSources.push_back(static_cast<int>(B));
  Result.ProtectedCalls = Calls;

  // A synchronous edge leaves at its call, not at the end of the basic
  // block. Check the entire ordinary prefix, but an epilogue after the last
  // throwing call cannot invalidate the frame at that earlier call. A block
  // that leads to another relevant block still contributes all its effects.
  std::vector<va_t> CheckedEnd(N, InvalidVA);
  for (const auto &[B, Sites] : Calls) {
    if (llvm::any_of(Low.Blocks[B].Succs, [&](int S) { return Relevant[S]; }))
      continue;
    const va_t Last = *Sites.rbegin();
    for (const auto &Insn : Low.Blocks[B].InstructionBoundaries)
      if (Insn.Address == Last)
        CheckedEnd[B] = Insn.Address + Insn.Size;
  }
  // An SEH scope guards the instructions that start inside its range, such
  // as the one at a protected call's return address that clang-cl includes.
  // A fault after the range belongs to no handler of this scope, so the
  // block's later epilogue is likewise left unchecked.
  for (size_t B = 0; B < N; ++B) {
    if (!GuardedEnd[B] || CheckedEnd[B] != InvalidVA ||
        llvm::any_of(Low.Blocks[B].Succs, [&](int S) { return Relevant[S]; }))
      continue;
    if (!Charge(Low.Blocks[B].InstructionBoundaries.size()))
      return Fail("frame propagation budget exhausted");
    va_t Last = InvalidVA;
    for (const auto &Insn : Low.Blocks[B].InstructionBoundaries)
      if (Insn.Address < GuardedEnd[B])
        Last = Insn.Address + Insn.Size;
    if (Last != InvalidVA && Last < Low.Blocks[B].EndAddr)
      CheckedEnd[B] = Last;
    CheckedEnd[B] = std::min(CheckedEnd[B], Epilogue(static_cast<int>(B)));
  }

  // X64 CodeOffset is the byte offset of the prologue instruction end,
  // not an index in the native unwind slot array.
  std::map<uint32_t, uint64_t> ExpectedAdjustments;
  std::optional<uint32_t> SetFramePointerOffset;
  uint32_t PreviousOffset = EH.PrologueSize;
  uint64_t FrameBytes = 0;
  // SP moves outside the protected range after a frame-register prologue.
  bool DynamicSP = IndependentSP;
  for (const UnwindOperation &Op : EH.UnwindOperations) {
    if (!Charge())
      return Fail("frame propagation budget exhausted");
    // A version 2 epilog descriptor locates an epilog for the unwinder. It
    // is not a prologue action and its offset is not a prologue position;
    // the decoded protected blocks below still prove SP stable.
    if (UnwindV2 && Op.Kind == UnwindOperationKind::Epilog)
      continue;
    if (!Op.CodeOffset || Op.CodeOffset > PreviousOffset)
      return Fail("invalid unwind instruction offset");
    PreviousOffset = Op.CodeOffset;
    uint64_t Bytes = 0;
    switch (Op.Kind) {
    case UnwindOperationKind::PushNonVolatile:
      Bytes = 8;
      break;
    case UnwindOperationKind::AllocateSmall:
    case UnwindOperationKind::AllocateLarge:
      Bytes = Op.StackOffset;
      if (!Bytes || Bytes % 8)
        return Fail("invalid fixed allocation");
      break;
    case UnwindOperationKind::SaveNonVolatile:
    case UnwindOperationKind::SaveNonVolatileFar:
    case UnwindOperationKind::SaveXMM128:
    case UnwindOperationKind::SaveXMM128Far:
      break;
    case UnwindOperationKind::SetFramePointer:
      if (!HasFrameRegister || SetFramePointerOffset)
        return Fail("frame register disagrees with UWOP_SET_FPREG");
      SetFramePointerOffset = Op.CodeOffset;
      break;
    default:
      return Fail("unwind action has no certified fixed SP effect");
    }
    if (Bytes) {
      if (!ExpectedAdjustments.emplace(Op.CodeOffset, Bytes).second ||
          Bytes > uint64_t(std::numeric_limits<int64_t>::max()) - FrameBytes)
        return Fail("conflicting or overflowing allocation");
      FrameBytes += Bytes;
    }
  }

  if (HasFrameRegister && !SetFramePointerOffset)
    return Fail("frame register disagrees with UWOP_SET_FPREG");

  auto Overlaps = [](const NdVar &V, uint64_t Reg) {
    return V.isReg() && V.Size && V.Offset < Reg + 8 && V.Offset + V.Size > Reg;
  };
  auto OverlapsSP = [&](const NdVar &V) {
    return Overlaps(V, TRI.StackPointer);
  };
  // Source calls do not explicitly read the physical return-slot address.
  // They still require a separate range proof before frame loads can be
  // projected. Keep actual handler SP reads unsupported when the fault can
  // leave more than one SP, including a return before restoring the frame.
  // A branch that constants of the handler's own path decide reaches only
  // its selected successor: a handler that clears a pointer and then tests
  // it never runs the ordinary path's stack argument stores.
  //
  // A step of SP by a constant, as around a call that makes room for its
  // callee, moves it without telling where it stands. What such a step
  // computes besides, its flags, carries the unknown position until it is
  // written again: nothing may store, branch on or pass on such a value.
  auto HandlerRestoresSPBeforeReading = [&]() -> std::optional<bool> {
    if (!Charge(N))
      return std::nullopt;
    const NdVar SP = NdVar::reg(TRI.StackPointer, TRI.PointerSize);
    // What a path into a block does not yet know: where SP stands, and the
    // registers and temporaries computed from it.
    struct Unknown {
      bool StackPointer = true;
      std::vector<NdVar> Derived;
      /// SP has just stepped down by a run-time amount: it is the address of
      /// the block that step allocated, which nothing else names.
      bool AtNewBlock = false;
    };
    const auto Covers = [](const NdVar &Whole, const NdVar &Part) {
      return Whole.Space == Part.Space && Whole.Offset <= Part.Offset &&
             Whole.Offset + Whole.Size >= Part.Offset + Part.Size;
    };
    const auto Meets = [](const NdVar &A, const NdVar &B) {
      return A.Space == B.Space && A.Size && B.Size &&
             A.Offset < B.Offset + B.Size && B.Offset < A.Offset + A.Size;
    };
    std::vector<std::optional<LowPathConstants>> Entry(N);
    std::vector<Unknown> Reaching(N);
    Entry[HandlerId].emplace();
    std::vector<int> Pending{HandlerId};
    while (!Pending.empty()) {
      if (!Charge())
        return std::nullopt;
      const int B = Pending.back();
      Pending.pop_back();
      Unknown State = Reaching[B];
      const auto Reads = [&](const NdVar &V) {
        return (State.StackPointer && OverlapsSP(V)) ||
               llvm::any_of(State.Derived,
                            [&](const NdVar &D) { return Meets(D, V); });
      };
      bool Settled = false;
      for (const LowOp &Op : Low.Blocks[B].Ops) {
        if (!Charge(Op.NumInputs + State.Derived.size() + 1))
          return std::nullopt;
        if (State.StackPointer &&
            (Op.Opcode == NdOp::INT_SUB || Op.Opcode == NdOp::INT_ADD) &&
            Op.NumInputs == 2 && Op.Output == SP && Op.Inputs[0] == SP &&
            Op.Inputs[1].isConst()) {
          State.AtNewBlock = false;
          continue;
        }
        // A step down by a size a page probe has walked allocates a block
        // below whatever SP was. A full copy of SP right there is that
        // block's address: new storage, which names nothing of the frame.
        if (State.StackPointer && Op.Opcode == NdOp::INT_SUB &&
            Op.NumInputs == 2 && Op.Output == SP && Op.Inputs[0] == SP &&
            !Op.Inputs[1].isConst() && !Reads(Op.Inputs[1]) &&
            ProbedAllocations && ProbedAllocations->count({Op.Addr, Op.Seq})) {
          State.AtNewBlock = true;
          continue;
        }
        if (State.StackPointer && State.AtNewBlock && Op.Opcode == NdOp::COPY &&
            Op.NumInputs == 1 && Op.Inputs[0] == SP && Op.Output.isReg() &&
            Op.Output.Size == TRI.PointerSize && !OverlapsSP(Op.Output)) {
          llvm::erase_if(State.Derived,
                         [&](const NdVar &D) { return Meets(Op.Output, D); });
          continue;
        }
        bool ReadsUnknown = false;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          ReadsUnknown |= Reads(Op.Inputs[I]);
        const bool Calls =
            Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
        if (ReadsUnknown) {
          // Only a computation into a register or a temporary carries the
          // unknown on. A realignment of SP is no step by a constant.
          if (Calls || Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::LOAD ||
              Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::BRANCH ||
              Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::INDIR_BR ||
              Op.Opcode == NdOp::INTRINSIC ||
              opcodeSupportsMemoryAddressSpace(Op.Opcode) ||
              (!Op.Output.isReg() && !Op.Output.isTemp()) || !Op.Output.Size ||
              OverlapsSP(Op.Output))
            return false;
          State.Derived.push_back(Op.Output);
          continue;
        }
        if (Op.Opcode == NdOp::RETURN && State.StackPointer)
          return false;
        if (Calls) {
          // The callee reads the registers it is passed. Its return leaves
          // the flags and every temporary behind.
          if (llvm::any_of(State.Derived, [&](const NdVar &D) {
                return D.isReg() && !TRI.isFlag(D.Offset, D.Size);
              }))
            return false;
          State.Derived.clear();
        } else if (Op.Output == SP) {
          State.StackPointer = false;
        } else if (Op.Output.Size) {
          if (OverlapsSP(Op.Output) && State.StackPointer)
            return false;
          llvm::erase_if(State.Derived,
                         [&](const NdVar &D) { return Covers(Op.Output, D); });
        }
        if (!State.StackPointer && State.Derived.empty()) {
          Settled = true;
          break;
        }
      }
      if (Settled)
        continue;
      LowPathConstants Facts = *Entry[B];
      for (int S : decidedLowSuccessors(Low, Low.Blocks[B], Facts)) {
        if (S < 0 || static_cast<size_t>(S) >= N || !Charge())
          return std::nullopt;
        // A block runs again only when fewer facts reach it, or more that
        // is unknown.
        bool Again = false;
        if (!Entry[S]) {
          Entry[S] = Facts;
          Reaching[S] = State;
          Again = true;
        } else {
          Again = Entry[S]->meet(Facts);
          if (State.StackPointer && !Reaching[S].StackPointer) {
            Reaching[S].StackPointer = true;
            Again = true;
          }
          if (!State.AtNewBlock && Reaching[S].AtNewBlock) {
            Reaching[S].AtNewBlock = false;
            Again = true;
          }
          for (const NdVar &D : State.Derived)
            if (llvm::none_of(Reaching[S].Derived, [&](const NdVar &Have) {
                  return Covers(Have, D);
                })) {
              Reaching[S].Derived.push_back(D);
              Again = true;
            }
        }
        if (Again)
          Pending.push_back(S);
      }
    }
    return true;
  };
  // `lea fp, [rsp + FrameOffset]` (`mov fp, rsp` for a zero offset): one
  // full-width copy of a value the same instruction computes as SP plus that
  // constant.
  auto SetsFramePointer = [&](const LowBlock &Block,
                              const LowInstructionBoundary &Boundary,
                              size_t Index) {
    return setsLowFramePointer(Block, Boundary, Index, FrameRegister,
                               EH.FrameOffset, TRI);
  };
  unsigned FramePointerWrites = 0;
  std::map<uint32_t, uint64_t> ActualAdjustments;
  std::map<va_t, uint64_t> DecodedAdjustments;
  for (size_t B = 0; B < N; ++B) {
    if (!Relevant[B])
      continue;
    const LowBlock &Block = Low.Blocks[B];
    if (!Charge(Block.Ops.size() + Block.InstructionBoundaries.size() + 1))
      return Fail("frame propagation budget exhausted");
    if (auto Error = validateLowInstructionBoundaries(
            Block, LowInstructionBoundaryRequirement::Required)) {
      llvm::consumeError(std::move(Error));
      return Fail("missing or invalid instruction provenance");
    }
    for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
      if (Boundary.Address >= CheckedEnd[B])
        continue;
      for (size_t I = Boundary.FirstOp; I < Boundary.FirstOp + Boundary.OpCount;
           ++I) {
        const LowOp &Op = Block.Ops[I];
        if (HasFrameRegister && Overlaps(Op.Output, FrameRegister)) {
          const uint64_t End = Boundary.Address + Boundary.Size;
          if (!Charge(I - Boundary.FirstOp + 1))
            return Fail("frame propagation budget exhausted");
          if (!InPrologue[B] || End > PrologueEnd ||
              End - Low.Entry != *SetFramePointerOffset ||
              !SetsFramePointer(Block, Boundary, I))
            return Fail("frame register is not set once by the prologue");
          ++FramePointerWrites;
          continue;
        }
        if (!OverlapsSP(Op.Output))
          continue;
        const bool AfterPrologue =
            !InPrologue[B] || Boundary.Address + Boundary.Size > PrologueEnd;
        if (HasFrameRegister && AfterPrologue &&
            (ProtectedBlock[B] || OrdinaryEntry) &&
            lowSEHFrameUseAdmitsUnreadEntrySP(Use, CxxContinuation) &&
            !Result.HasVaryingEntrySP) {
          const auto Unobserved = HandlerRestoresSPBeforeReading();
          if (!Unobserved)
            return Fail("frame propagation budget exhausted");
          Result.HasVaryingEntrySP = *Unobserved;
        }
        if (HasFrameRegister && AfterPrologue &&
            (!ProtectedBlock[B] || Result.HasVaryingEntrySP)) {
          DynamicSP = true;
          continue;
        }
        if (!InPrologue[B] || Boundary.Address + Boundary.Size > PrologueEnd ||
            Op.Opcode != NdOp::INT_SUB || Op.Output.Size != 8 ||
            Op.Output.Offset != TRI.StackPointer || Op.NumInputs != 2 ||
            Op.Inputs[0] != NdVar::reg(TRI.StackPointer, 8) ||
            !Op.Inputs[1].isConst() || Op.Inputs[1].Size != 8)
          return Fail(
              "SP is not stable from prologue through protected scope at " +
              std::to_string(Boundary.Address));
        const uint32_t Offset =
            static_cast<uint32_t>(Boundary.Address + Boundary.Size - Low.Entry);
        if (!ActualAdjustments.emplace(Offset, Op.Inputs[1].Offset).second)
          return Fail("multiple SP definitions at an unwind instruction");
        DecodedAdjustments.emplace(Boundary.Address, Op.Inputs[1].Offset);
      }
    }
  }
  if (HasFrameRegister && FramePointerWrites != 1)
    return Fail("frame register is not set once by the prologue");
  if (ExpectedAdjustments != ActualAdjustments)
    return Fail("decoded prologue disagrees with unwind allocation");
  for (const auto &[Target, Sources] : LocalUnwindSources)
    if (Relevant[Target] || (IsLocalUnwindTarget && Target == HandlerId)) {
      Result.HasRelevantLocalUnwind = true;
      for (const auto &[Source, Offset] : Sources)
        if (DynamicSP || !Relevant[Source] || !Reachable[Source] ||
            (Offset != HandlerUnwindFrame &&
             Offset != -static_cast<int64_t>(FrameBytes)))
          return Fail("local-unwind call does not carry the protected frame");
    }
  // Ordinary flow into a shared handler is not proven to bring the SP the
  // dispatcher resumes with once SP moves on the way in.
  if (DynamicSP && OrdinaryEntry && !IndependentSP && !Result.HasVaryingEntrySP)
    return Fail("SP moves before a handler that ordinary flow also enters");
  Result.FrameBytes = FrameBytes;
  Result.DynamicSP = DynamicSP;
  Result.HasIndependentEntries = IndependentSP;
  Result.RelevantBlocks = std::move(Relevant);
  Result.PrologueBlocks = InPrologue;
  Result.ProtectedBlocks = std::move(ProtectedBlock);
  Result.CheckedEnd = std::move(CheckedEnd);
  Result.DecodedAdjustments = std::move(DecodedAdjustments);
  return Result;
}

llvm::Expected<LowSEHEstablisherFrame> proveLowSEHEstablisherFrame(
    const LowFunc &Low, va_t Handler, const TargetRegInfo &TRI,
    bool OrdinaryEntry, size_t &WorkRemaining,
    llvm::StringRef LocalUnwindDigest, bool CxxContinuation, LowSEHFrameUse Use,
    llvm::ArrayRef<LowSEHLocalUnwindExitSource> Exits,
    const std::set<LowOpSite> *ProbedAllocations) {
  std::optional<FrameCFG> CFG;
  return proveInFrameCFG(Low, Handler, TRI, OrdinaryEntry, WorkRemaining,
                         LocalUnwindDigest, CxxContinuation, CFG, Use, Exits,
                         ProbedAllocations);
}

namespace {
/// What every termination handler of one parent shares, validated once: the
/// unwind contract, the decoded ordinary CFG with its predecessors, and the
/// prologue's allocations by unwind-code offset. A handler's proof then walks
/// only the code its scopes guard, as proveInFrameCFG reuses its frame CFG.
struct TerminationFrame {
  std::vector<std::vector<int>> Preds;
  std::map<uint32_t, uint64_t> ExpectedAdjustments;
  uint64_t FrameBytes = 0;
  va_t PrologueEnd = 0;
  /// The blocks that hold the prologue, in address order
  /// (lowSEHPrologueBlocks), and each block's membership.
  std::vector<int> Prologue;
  std::vector<bool> InPrologue;
  /// The frame register and the end of the prologue instruction that sets it,
  /// by unwind-code offset, in a function that has one.
  std::optional<uint64_t> FrameRegister;
  uint32_t SetFramePointerOffset = 0;
};

llvm::Error terminationFrameError(const std::string &Why) {
  return llvm::createStringError(llvm::errc::not_supported,
                                 "termination handler frame: " + Why);
}

bool chargeTerminationWork(size_t &WorkRemaining, size_t Amount = 1) {
  if (Amount > WorkRemaining) {
    WorkRemaining = 0;
    return false;
  }
  WorkRemaining -= Amount;
  return true;
}

/// The runtime enters a termination handler only while it unwinds, never with
/// an SP of its own: the handler sees the parent's frame solely through the
/// EstablisherFrame argument. RtlVirtualUnwind takes that argument from the
/// parent's SP at the unwound instruction when the parent has no frame
/// register, so every instruction a scope guards must run with one certified
/// SP; with a frame register, that register must hold its one value. This
/// repeats the unwind-action accounting of the in-function proof above, and
/// the unit tests require both to agree.
llvm::Expected<TerminationFrame>
prepareTerminationFrame(const LowFunc &Low, const TargetRegInfo &TRI,
                        size_t &WorkRemaining,
                        bool AllowFrameRegister = false) {
  auto Fail = terminationFrameError;
  auto Charge = [&](size_t Amount = 1) {
    return chargeTerminationWork(WorkRemaining, Amount);
  };
  if (TRI.TheArch != Arch::X64 || TRI.PointerSize != 8 ||
      !Low.ExceptionMetadata || !Low.ExceptionMetadata->SEH)
    return Fail("unsupported architecture or missing exception metadata");
  const ExceptionFunction &EH = *Low.ExceptionMetadata;
  const bool UnwindV1 =
      EH.Encoding == ExceptionEncoding::X64UnwindV1 && EH.UnwindVersion == 1;
  const bool UnwindV2 =
      EH.Encoding == ExceptionEncoding::X64UnwindV2 && EH.UnwindVersion == 2;
  // A frame register establishes the frame from that register instead; its
  // allocations after UWOP_SET_FPREG do not move the establisher.
  const bool HasFrameRegister = EH.FrameRegister != 0;
  if (EH.ParseStatus != ExceptionParseStatus::Complete ||
      (!UnwindV1 && !UnwindV2) || EH.Kind != RuntimeFunctionKind::Primary ||
      EH.ChainedPrimaryRange || EH.ChainedUnwindInfoRVA ||
      EH.PrimaryFunctionIndex || (EH.UnwindFlags & ~3u) ||
      (HasFrameRegister && !AllowFrameRegister) ||
      (!HasFrameRegister && EH.FrameOffset) || EH.CodeRange.Begin != Low.Entry)
    return Fail("unsupported unwind or frame-register contract");
  if (!Low.hasCompleteLiftCoverage() || Low.Blocks.empty() ||
      Low.Blocks.front().StartAddr != Low.Entry ||
      EH.PrologueSize > EH.CodeRange.End - Low.Entry)
    return Fail("missing decoded prologue");
  TerminationFrame Frame;
  Frame.PrologueEnd = Low.Entry + EH.PrologueSize;

  const size_t N = Low.Blocks.size();
  std::map<int, size_t> Positions;
  for (size_t B = 0; B < N; ++B) {
    if (!Charge())
      return Fail("work budget exhausted");
    if (Low.Blocks[B].Id != static_cast<int>(B))
      return Fail("noncanonical block identity");
    Positions.emplace(Low.Blocks[B].Id, B);
  }
  // Where the runtime puts the establisher depends on the prologue and on the
  // SP writes of the paths the function takes. What is made of the answer
  // traps where a dispatch has no proved target, so those paths are the
  // published ones.
  if (!completeLowSEHFrameCFG(Low, Positions, WorkRemaining,
                              LowSEHDispatches::Source))
    return Fail("incomplete decoded CFG");
  Frame.Preds.resize(N);
  for (size_t B = 0; B < N; ++B) {
    if (!Charge(Low.Blocks[B].Succs.size() + 1))
      return Fail("work budget exhausted");
    for (int S : Low.Blocks[B].Succs) {
      if (S < 0 || static_cast<size_t>(S) >= N)
        return Fail("invalid ordinary CFG");
      Frame.Preds[S].push_back(static_cast<int>(B));
    }
  }
  if (!Frame.Preds[0].empty())
    return Fail("ordinary control flow re-enters the prologue");
  if (!Charge(N))
    return Fail("work budget exhausted");
  auto Prologue = lowSEHPrologueBlocks(Low, Frame.PrologueEnd, Frame.Preds);
  if (!Prologue)
    return Fail("nonlinear prologue is not certified");
  Frame.InPrologue.assign(N, false);
  for (int B : *Prologue)
    Frame.InPrologue[B] = true;
  Frame.Prologue = std::move(*Prologue);

  // The codes run from the prologue's last instruction back to its first;
  // output reads them again the same way (decodeX64UnwindFrame).
  auto Decoded = decodeX64UnwindFrame(EH, AllowFrameRegister, &WorkRemaining);
  if (!Decoded)
    return Fail(llvm::toString(Decoded.takeError()));
  Frame.ExpectedAdjustments = std::move(Decoded->Adjustments);
  Frame.FrameBytes = Decoded->EstablisherBytes;
  if (Decoded->FrameRegister) {
    Frame.FrameRegister = x86reg::generalReg(*Decoded->FrameRegister);
    Frame.SetFramePointerOffset = Decoded->SetFramePointerOffset;
  }
  return Frame;
}

/// One callback's half of the proof against \p Frame: the scopes it terminates
/// or filters, every ordinary path into their guarded code, and the SP writes
/// on those paths.  The dispatcher passes a filter the same EstablisherFrame
/// as a termination handler, from where the exception struck.
llvm::Expected<uint64_t>
proveTerminationHandler(const LowFunc &Low, const TerminationFrame &Frame,
                        va_t Handler, const TargetRegInfo &TRI,
                        size_t &WorkRemaining,
                        const std::set<va_t> &HandlerUnwindTargets = {}) {
  auto Fail = terminationFrameError;
  auto Charge = [&](size_t Amount = 1) {
    return chargeTerminationWork(WorkRemaining, Amount);
  };
  const ExceptionFunction &EH = *Low.ExceptionMetadata;
  if (!Handler || EH.ownsCode(Handler))
    return Fail("unsupported unwind or frame-register contract");
  const va_t PrologueEnd = Frame.PrologueEnd;
  const auto &Preds = Frame.Preds;
  const size_t N = Low.Blocks.size();

  // Blocks an instruction of a scope guards, with the end of the guarded part
  // of each: an exception can only unwind from inside the range.
  std::vector<va_t> GuardedEnd(N, 0);
  std::vector<int> Work;
  auto AddScope = [&](const SEHScopeRecord &Scope) -> llvm::Error {
    const auto Range = getSemanticSEHGuardedRange(Scope, Arch::X64, EH);
    if (Scope.ParseStatus != ExceptionParseStatus::Complete || !Range ||
        (Range->Begin < PrologueEnd && Range->End > Low.Entry))
      return Fail("protected scope overlaps an incomplete prologue");
    if (!Charge(N))
      return Fail("work budget exhausted");
    bool Any = false;
    for (size_t B = 0; B < N; ++B) {
      const LowBlock &Block = Low.Blocks[B];
      if (Block.StartAddr >= Range->End || Block.EndAddr <= Range->Begin)
        continue;
      Any = true;
      const va_t Epilogue =
          lowSEHEpilogueStart(Block, Frame.FrameRegister.value_or(0), TRI);
      if (Epilogue == Block.StartAddr)
        continue;
      GuardedEnd[B] = std::max(GuardedEnd[B],
                               std::min({Range->End, Block.EndAddr, Epilogue}));
      Work.push_back(static_cast<int>(B));
    }
    if (!Any)
      return Fail("protected scope has no decoded code");
    return llvm::Error::success();
  };
  std::optional<SEHScopeKind> Role;
  for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
    if (!Charge())
      return Fail("work budget exhausted");
    if (Scope.FilterOrFinallyVA != Handler)
      continue;
    if ((Scope.Kind != SEHScopeKind::Finally &&
         Scope.Kind != SEHScopeKind::Filter) ||
        (Role && *Role != Scope.Kind))
      return Fail("handler is both a filter and a termination callback");
    if (auto Error = AddScope(Scope))
      return std::move(Error);
    Role = Scope.Kind;
  }
  if (!Role)
    return Fail("handler terminates no scope of this function");

  // Every ordinary path into a guarded instruction participates. A root the
  // dispatcher resumes is an __except handler of this function, entered with
  // the SP of its own scope, whose instructions then join the proof.
  std::vector<bool> Relevant(N, false);
  bool HandlerUnwindRoot = false;
  while (!Work.empty()) {
    if (!Charge())
      return Fail("work budget exhausted");
    const int B = Work.back();
    Work.pop_back();
    if (Relevant[B])
      continue;
    Relevant[B] = true;
    if (!Charge(Preds[B].size()))
      return Fail("work budget exhausted");
    Work.insert(Work.end(), Preds[B].begin(), Preds[B].end());
    if (B == 0 || !Preds[B].empty())
      continue;
    const va_t Start = Low.Blocks[B].StartAddr;
    // A handler's certified unwind resumes on the frame its scope runs on: the
    // code of every termination scope joins the proof once.
    if (HandlerUnwindTargets.count(Start)) {
      if (!HandlerUnwindRoot)
        for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
          if (!Charge())
            return Fail("work budget exhausted");
          if (Scope.Kind != SEHScopeKind::Finally)
            continue;
          if (auto Error = AddScope(Scope))
            return std::move(Error);
        }
      HandlerUnwindRoot = true;
      continue;
    }
    if (Low.OrdinaryModuleAnalysisRoots.count(Start) ||
        llvm::any_of(Low.SEHLocalUnwindContinuations,
                     [&](const auto &Entry) { return Entry.Target == Start; }))
      return Fail("protected code has an independent entry");
    bool Resumed = false;
    for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
      if (!Charge())
        return Fail("work budget exhausted");
      if (Scope.HandlerVA != Start || Scope.Kind == SEHScopeKind::Finally)
        continue;
      if (auto Error = AddScope(Scope))
        return std::move(Error);
      Resumed = true;
    }
    if (!Resumed)
      return Fail("protected code has an independent entry");
  }
  if (!Relevant[0])
    return Fail("protected code is unreachable from the entry");
  // Every path into the guarded code runs the whole prologue. One that leaves
  // it early, as a shrink-wrapped test returns at once, reaches none.
  for (size_t I = 0; I + 1 < Frame.Prologue.size(); ++I) {
    const LowBlock &Block = Low.Blocks[Frame.Prologue[I]];
    if (!Charge(Block.Succs.size() + 1))
      return Fail("work budget exhausted");
    for (int S : Block.Succs)
      if (S != Frame.Prologue[I + 1] && Relevant[static_cast<size_t>(S)])
        return Fail("a path into a protected scope leaves the prologue early");
  }

  // The prologue's SP writes are exactly those allocations. Nothing else on
  // the way to or inside the guarded code writes SP; after the last guarded
  // instruction of a block that leads nowhere relevant, an epilogue may.
  std::map<uint32_t, uint64_t> ActualAdjustments;
  unsigned FramePointerWrites = 0;
  for (size_t B = 0; B < N; ++B) {
    if (!Relevant[B])
      continue;
    const LowBlock &Block = Low.Blocks[B];
    if (!Charge(Block.Ops.size() + Block.InstructionBoundaries.size() +
                Block.Succs.size() + 1))
      return Fail("work budget exhausted");
    const bool LeadsOn = llvm::any_of(
        Block.Succs, [&](int S) { return Relevant[static_cast<size_t>(S)]; });
    const va_t CheckedEnd =
        LeadsOn || !GuardedEnd[B] ? Block.EndAddr : GuardedEnd[B];
    for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
      if (Boundary.Address >= CheckedEnd)
        continue;
      for (size_t I = Boundary.FirstOp; I < Boundary.FirstOp + Boundary.OpCount;
           ++I) {
        const LowOp &Op = Block.Ops[I];
        // The establisher is the frame register's one value from the prologue
        // on.
        if (Frame.FrameRegister && Op.Output.isReg() && Op.Output.Size &&
            Op.Output.Offset < *Frame.FrameRegister + 8 &&
            *Frame.FrameRegister < Op.Output.Offset + Op.Output.Size) {
          if (!Frame.InPrologue[B] ||
              Boundary.Address + Boundary.Size > PrologueEnd ||
              Boundary.Address + Boundary.Size - Low.Entry !=
                  Frame.SetFramePointerOffset ||
              !setsLowFramePointer(Block, Boundary, I, *Frame.FrameRegister,
                                   EH.FrameOffset, TRI))
            return Fail("frame register is not set once by the prologue");
          ++FramePointerWrites;
          continue;
        }
        if (!Op.Output.isReg() || !Op.Output.Size ||
            Op.Output.Offset >= TRI.StackPointer + 8 ||
            Op.Output.Offset + Op.Output.Size <= TRI.StackPointer)
          continue;
        const bool InPrologue = Frame.InPrologue[B] &&
                                Boundary.Address + Boundary.Size <= PrologueEnd;
        // Past the prologue RtlVirtualUnwind takes the establisher from the
        // frame register, so an allocation of a computed size (`_alloca`)
        // moves SP and not the frame.
        if (Frame.FrameRegister && !InPrologue)
          continue;
        if (!InPrologue || Op.Opcode != NdOp::INT_SUB || Op.Output.Size != 8 ||
            Op.Output.Offset != TRI.StackPointer || Op.NumInputs != 2 ||
            Op.Inputs[0] != NdVar::reg(TRI.StackPointer, 8) ||
            !Op.Inputs[1].isConst() || Op.Inputs[1].Size != 8)
          return Fail("SP is not stable from prologue through protected scope");
        const uint32_t Offset =
            static_cast<uint32_t>(Boundary.Address + Boundary.Size - Low.Entry);
        if (!ActualAdjustments.emplace(Offset, Op.Inputs[1].Offset).second)
          return Fail("multiple SP definitions at an unwind instruction");
      }
    }
  }
  if (Frame.FrameRegister && FramePointerWrites != 1)
    return Fail("frame register is not set once by the prologue");
  if (Frame.ExpectedAdjustments != ActualAdjustments)
    return Fail("decoded prologue disagrees with unwind allocation");
  return Frame.FrameBytes;
}
} // namespace

llvm::Expected<uint64_t> proveLowSEHTerminationFrame(const LowFunc &Low,
                                                     va_t Handler,
                                                     const TargetRegInfo &TRI,
                                                     size_t &WorkRemaining) {
  auto Frame = prepareTerminationFrame(Low, TRI, WorkRemaining,
                                       /*AllowFrameRegister=*/true);
  if (!Frame)
    return Frame.takeError();
  return proveTerminationHandler(Low, *Frame, Handler, TRI, WorkRemaining);
}

llvm::Expected<uint64_t> proveLowSEHFixedFrame(const LowFunc &Low,
                                               const TargetRegInfo &TRI,
                                               size_t &WorkRemaining) {
  auto Frame = prepareTerminationFrame(Low, TRI, WorkRemaining);
  if (!Frame)
    return Frame.takeError();
  // The decoded prologue makes exactly the allocations the unwind codes
  // record, at the same instruction ends.
  std::map<uint32_t, uint64_t> ActualAdjustments;
  for (int B : Frame->Prologue) {
    const LowBlock &Prologue = Low.Blocks[B];
    if (!chargeTerminationWork(WorkRemaining,
                               Prologue.Ops.size() +
                                   Prologue.InstructionBoundaries.size()))
      return terminationFrameError("work budget exhausted");
    for (const LowInstructionBoundary &Boundary :
         Prologue.InstructionBoundaries) {
      if (Boundary.Address >= Frame->PrologueEnd)
        break;
      for (size_t I = Boundary.FirstOp;
           I < Boundary.FirstOp + Boundary.OpCount && I < Prologue.Ops.size();
           ++I) {
        const LowOp &Op = Prologue.Ops[I];
        if (!Op.Output.isReg() || !Op.Output.Size ||
            Op.Output.Offset >= TRI.StackPointer + 8 ||
            Op.Output.Offset + Op.Output.Size <= TRI.StackPointer)
          continue;
        if (Op.Opcode != NdOp::INT_SUB || Op.Output.Size != 8 ||
            Op.Output.Offset != TRI.StackPointer || Op.NumInputs != 2 ||
            Op.Inputs[0] != NdVar::reg(TRI.StackPointer, 8) ||
            !Op.Inputs[1].isConst() || Op.Inputs[1].Size != 8 ||
            !ActualAdjustments
                 .emplace(static_cast<uint32_t>(Boundary.Address +
                                                Boundary.Size - Low.Entry),
                          Op.Inputs[1].Offset)
                 .second)
          return terminationFrameError(
              "prologue SP write is not an unwind allocation");
      }
    }
  }
  if (ActualAdjustments != Frame->ExpectedAdjustments)
    return terminationFrameError(
        "decoded prologue disagrees with unwind allocation");
  return Frame->FrameBytes;
}

namespace {

/// A word the entry-block walk tracks: an argument register's incoming value,
/// or an address at a displacement from the entry stack pointer.
struct HomedWord {
  enum Kind : uint8_t { Unknown, Argument, StackAddress };
  Kind K = Unknown;
  unsigned Position = 0;
  int64_t Displacement = 0;
};

/// The words each operation's result holds, over one block's operations.
class HomedWalk {
public:
  explicit HomedWalk(const TargetRegInfo &TRI) : TRI(TRI) {}

  void setRegister(uint64_t Reg, HomedWord Word) { Registers[Reg] = Word; }

  HomedWord read(const NdVar &V) const {
    const auto &Words = V.isTemp() ? Temps : Registers;
    if (!V.isTemp() && !V.isReg())
      return {};
    const auto It = Words.find(V.Offset);
    if (It == Words.end())
      return {};
    if (V.Size == TRI.PointerSize)
      return It->second;
    // The low bytes of an argument register are its argument's (`mov
    // [rsp+0x10],edx` homes an `int`).
    return !V.isTemp() && V.Size && V.Size < TRI.PointerSize &&
                   It->second.K == HomedWord::Argument
               ? It->second
               : HomedWord{};
  }

  /// Run a value operation; a store is the caller's to read before this.
  void step(const LowOp &Op) {
    HomedWord Result;
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
      Result = read(Op.Inputs[0]);
    } else if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
               Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
               Op.Output.Size == TRI.PointerSize) {
      Result = read(Op.Inputs[0]);
      if (Result.K == HomedWord::StackAddress) {
        const int64_t Step = static_cast<int64_t>(Op.Inputs[1].Offset);
        Result.Displacement += Op.Opcode == NdOp::INT_ADD ? Step : -Step;
      } else {
        Result = {};
      }
    }
    write(Op.Output, Result);
  }

private:
  const TargetRegInfo &TRI;
  std::map<uint64_t, HomedWord> Registers;
  std::map<uint64_t, HomedWord> Temps;

  void write(const NdVar &V, const HomedWord &Word) {
    if (V.isTemp()) {
      Temps[V.Offset] = V.Size == TRI.PointerSize ? Word : HomedWord{};
      return;
    }
    if (!V.isReg() || !V.Size)
      return;
    // Any write that overlaps a register ends what the walk knows of it.
    const uint64_t Base = V.Offset - V.Offset % TRI.PointerSize;
    Registers[Base] =
        V.Offset == Base && V.Size == TRI.PointerSize ? Word : HomedWord{};
  }
};

} // namespace

std::map<int64_t, SEHHomedArgument>
collectLowSEHHomedArguments(const LowFunc &Low, Arch TargetArch) {
  std::map<int64_t, SEHHomedArgument> Homed;
  if (TargetArch != Arch::X64 || !Low.ExceptionMetadata ||
      !Low.ExceptionMetadata->SEH || Low.Blocks.empty())
    return Homed;
  const ExceptionFunction &EH = *Low.ExceptionMetadata;
  va_t FirstProtected = InvalidVA;
  bool Callbacks = false;
  for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
    Callbacks |=
        Scope.Kind == SEHScopeKind::Finally ||
        (Scope.Kind == SEHScopeKind::Filter && Scope.FilterOrFinallyVA &&
         !EH.ownsCode(Scope.FilterOrFinallyVA));
    FirstProtected = std::min(FirstProtected, Scope.GuardedRange.Begin);
  }
  if (!Callbacks)
    return Homed;
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  const llvm::ArrayRef<uint64_t> Arguments =
      TRI.integerParamRegs(BinaryFormat::COFF);
  // The stores of the entry block, up to the first code that can leave it.
  HomedWalk Entry(TRI);
  HomedWord SP;
  SP.K = HomedWord::StackAddress;
  Entry.setRegister(TRI.StackPointer, SP);
  for (size_t I = 0; I < Arguments.size(); ++I) {
    HomedWord Word;
    Word.K = HomedWord::Argument;
    Word.Position = static_cast<unsigned>(I);
    Entry.setRegister(Arguments[I], Word);
  }
  size_t Budget = limits::kMaxSEHEstablisherFrameWork;
  std::optional<int64_t> BodySP;
  for (const LowOp &Op : Low.Blocks.front().Ops) {
    if (!Budget--)
      return {};
    if (Op.Addr >= FirstProtected || Op.Opcode == NdOp::CALL ||
        Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode == NdOp::INTRINSIC && !lowIntrinsicMovesX87State(Op)) ||
        Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::BRANCH ||
        Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::INDIR_BR)
      break;
    if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
      const HomedWord Address = Entry.read(Op.Inputs[0]);
      const HomedWord Value = Entry.read(Op.Inputs[1]);
      if (Address.K == HomedWord::StackAddress &&
          Value.K == HomedWord::Argument)
        Homed.emplace(Address.Displacement,
                      SEHHomedArgument{Value.Position, Op.Inputs[1].Size});
      continue;
    }
    Entry.step(Op);
  }
  if (Homed.empty())
    return Homed;
  // The walk below runs each block other than the entry at the body SP. A
  // prologue that continues past the entry block runs before that SP holds.
  if (Low.Blocks.front().EndAddr < Low.Entry + EH.PrologueSize)
    return {};

  // Nothing else the function computes from its stack pointer writes a slot.
  size_t WorkRemaining = limits::kMaxSEHEstablisherFrameWork;
  auto Bytes = proveLowSEHFixedFrame(Low, TRI, WorkRemaining);
  if (!Bytes) {
    llvm::consumeError(Bytes.takeError());
    return {};
  }
  BodySP = -static_cast<int64_t>(*Bytes);
  std::map<int64_t, unsigned> Seen;
  for (size_t B = 0; B < Low.Blocks.size(); ++B) {
    HomedWalk Walk(TRI);
    HomedWord Start;
    Start.K = HomedWord::StackAddress;
    Start.Displacement = B ? *BodySP : 0;
    Walk.setRegister(TRI.StackPointer, Start);
    if (!B)
      for (size_t I = 0; I < Arguments.size(); ++I) {
        HomedWord Word;
        Word.K = HomedWord::Argument;
        Word.Position = static_cast<unsigned>(I);
        Walk.setRegister(Arguments[I], Word);
      }
    for (const LowOp &Op : Low.Blocks[B].Ops) {
      if (!Budget--)
        return {};
      if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2) {
        Walk.step(Op);
        continue;
      }
      const HomedWord Address = Walk.read(Op.Inputs[0]);
      if (Address.K != HomedWord::StackAddress)
        continue;
      const int64_t Size = Op.Inputs[1].Size;
      for (auto It = Homed.begin(); It != Homed.end();) {
        const bool Touches =
            Address.Displacement < It->first + It->second.Bytes &&
            It->first < Address.Displacement + Size;
        const HomedWord Value = Walk.read(Op.Inputs[1]);
        const bool Same = Address.Displacement == It->first &&
                          Value.K == HomedWord::Argument &&
                          Value.Position == It->second.Position &&
                          Size == It->second.Bytes && !B;
        if (Touches && !Same)
          It = Homed.erase(It);
        else
          ++It;
      }
    }
  }
  return Homed;
}

std::map<va_t, uint64_t>
collectLowSEHTerminationFrames(const LowFunc &Low, Arch TargetArch,
                               const std::set<va_t> &HandlerUnwindTargets) {
  std::map<va_t, uint64_t> Frames;
  if (TargetArch != Arch::X64 || !Low.ExceptionMetadata ||
      !Low.ExceptionMetadata->SEH)
    return Frames;
  std::set<va_t> Handlers;
  for (const SEHScopeRecord &Scope : Low.ExceptionMetadata->SEH->Scopes)
    if ((Scope.Kind == SEHScopeKind::Finally ||
         Scope.Kind == SEHScopeKind::Filter) &&
        Scope.FilterOrFinallyVA &&
        !Low.ExceptionMetadata->ownsCode(Scope.FilterOrFinallyVA))
      Handlers.insert(Scope.FilterOrFinallyVA);
  if (Handlers.empty())
    return Frames;
  // The CFG and prologue facts are the parent's, so validate them once; each
  // handler then has its own budget for the code its scopes guard.
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  size_t PrepareWork = limits::kMaxSEHEstablisherFrameWork;
  auto Frame = prepareTerminationFrame(Low, TRI, PrepareWork,
                                       /*AllowFrameRegister=*/true);
  if (!Frame) {
    llvm::consumeError(Frame.takeError());
    return Frames;
  }
  for (va_t Handler : Handlers) {
    size_t WorkRemaining = limits::kMaxSEHEstablisherFrameWork;
    auto Bytes = proveTerminationHandler(Low, *Frame, Handler, TRI,
                                         WorkRemaining, HandlerUnwindTargets);
    if (!Bytes) {
      llvm::consumeError(Bytes.takeError());
      continue;
    }
    Frames.emplace(Handler, *Bytes);
  }
  return Frames;
}

std::map<va_t, LowSEHEstablisherFrame>
proveLowSEHHandlerFrames(const LowFunc &Low, llvm::ArrayRef<va_t> Handlers,
                         const TargetRegInfo &TRI, size_t &WorkRemaining,
                         llvm::StringRef LocalUnwindDigest) {
  std::optional<FrameCFG> CFG;
  std::map<va_t, LowSEHEstablisherFrame> Results;
  for (va_t Handler : Handlers) {
    if (Low.Blocks.size() > WorkRemaining) {
      WorkRemaining = 0;
      return {};
    }
    WorkRemaining -= Low.Blocks.size();
    const auto Block = llvm::find_if(
        Low.Blocks, [&](const LowBlock &B) { return B.StartAddr == Handler; });
    if (Block == Low.Blocks.end())
      continue;
    auto Frame = proveInFrameCFG(Low, Handler, TRI, !Block->Preds.empty(),
                                 WorkRemaining, LocalUnwindDigest, false, CFG,
                                 LowSEHFrameUse::InvocationIdentity);
    if (!Frame) {
      llvm::consumeError(Frame.takeError());
      if (!WorkRemaining)
        return {};
      continue;
    }
    Results.emplace(Handler, std::move(*Frame));
  }
  return Results;
}

} // namespace neverd
