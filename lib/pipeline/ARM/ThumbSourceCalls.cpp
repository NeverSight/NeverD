//===- ThumbSourceCalls.cpp - Evidence from Thumb callers ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ThumbSourceCalls.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace neverd::pipeline_detail {
namespace {
struct CallerBudget {
  size_t Scans = ::neverd::limits::pipeline::kSourceCallerScanBytes;
  size_t Frames = ::neverd::limits::pipeline::kSourceCallerFrames;
  size_t Bytes = ::neverd::limits::pipeline::kSourceCallerFrameBytes;
};

// Conditional and short jumps are not included in the BL scan. Even a
// possible jump to a forwarding entry invalidates the caller proof. Decode
// only the Thumb prefixes that can carry B, B<c>, CBZ or CBNZ. No such
// pattern, or literal data that resembles one, supplies positive evidence.
bool mayJumpTo(Decoder &Dec, const Segment &S,
               llvm::function_ref<bool(va_t)> Matches) {
  for (size_t I = 0; I + 2 <= S.Data.size(); I += 2) {
    const auto High = S.Data[I + 1];
    if ((High & 0xf0) != 0xd0 && (High & 0xf8) != 0xe0 &&
        (High & 0xf5) != 0xb1 && (High & 0xf8) != 0xf0)
      continue;
    DecodedInsn Insn;
    if (!Dec.decodeOneLight(S.Data.data() + I, S.Data.size() - I, S.VA + I,
                            Insn) ||
        (Insn.Id != ARM_INS_B && Insn.Id != ARM_INS_CBZ &&
         Insn.Id != ARM_INS_CBNZ))
      continue;
    const auto &Arm = Insn.Raw->detail->arm;
    if (!Arm.op_count)
      return true;
    const auto &Dest = Arm.operands[Arm.op_count - 1];
    if (Dest.type != ARM_OP_IMM || Matches(static_cast<uint32_t>(Dest.imm)))
      return true;
  }
  return false;
}

bool scanThumbCalls(
    const BinaryImage &Img, llvm::function_ref<bool(va_t)> Matches,
    llvm::function_ref<void(va_t, const LowFunc &, const LowBlock &, size_t)>
        Visit,
    CallerBudget &Budget, bool CheckEscapes) {
  for (const auto &S : Img.Segments)
    if (CheckEscapes || S.isExecutable()) {
      if (S.Data.size() > Budget.Scans || (S.isExecutable() && (S.VA & 1)))
        return false;
      Budget.Scans -= S.Data.size();
    }
  // A BL-shaped word can be literal data. Treat it as a demand for
  // confirmation, not instruction or argument evidence.
  auto Scan = [&](auto Visit) {
    for (const auto &S : Img.Segments)
      if (S.isExecutable())
        forEachDirectBranch(Img.Arch, InstructionMode::Thumb, S.Data.data(),
                            S.Data.size(), S.VA, Visit);
  };
  const auto Width = getDirectBranchLength(Img.Arch);
  auto IsCall = [&](va_t VA) {
    const auto *Bytes = Img.readVA(VA, Width);
    if (!Bytes || !Img.hasExecutableCodeOwnerRange(VA, Width) ||
        Img.instructionModeAt(VA) != InstructionMode::Thumb)
      return false;
    auto Branch = decodeDirectBranch(Img.Arch, InstructionMode::Thumb, Bytes,
                                     Width, VA, {.Calls = true});
    return Branch && Branch->TargetIsThumb;
  };
  struct Site {
    va_t Target;
    va_t Entry = InvalidVA;
    bool Found = false;
  };
  std::map<va_t, Site> Sites;
  bool Complete = true;
  Scan([&](va_t VA, va_t Target) {
    if (!Matches(Target))
      return;
    if (!IsCall(VA) ||
        Sites.size() >=
            ::neverd::limits::pipeline::kSourceCallerFrameBytes / Width ||
        !Sites.emplace(VA, Site{Target}).second)
      Complete = false;
  });
  if (!Complete || Sites.empty())
    return false;

  // A single-function run need not discover every function. Use the
  // nearest preceding direct-call target as a possible frame start.
  // Confirm each site in that function's original LowIR basic block.
  auto Anchor = [&](va_t Address) {
    auto It = Sites.lower_bound(Address);
    if (It != Sites.end() &&
        (It->second.Entry == InvalidVA || It->second.Entry < Address))
      It->second.Entry = Address;
  };
  if (Img.Entry && Img.Entry != InvalidVA)
    Anchor(Img.Entry & ~va_t(1));
  for (const auto &S : Img.Symbols)
    if (S.IsFunc && !S.IsBoundaryGuess)
      Anchor(S.Addr & ~va_t(1));
  Scan([&](va_t VA, va_t Target) {
    if (Target <= Sites.rbegin()->first && IsCall(VA))
      Anchor(Target);
  });
  Decoder Dec;
  if (!Dec.init(Img))
    return false;
  Dec.readsWholeFunctions();
  if (CheckEscapes) {
    // A Thumb pointer to a target is a veto. A pointer to a prologue is
    // only a candidate start for a callback with no incoming BL. As for
    // ordinary direct callers, require the actual call in its lifted CFG.
    for (const auto &S : Img.Segments) {
      if (S.isExecutable() && mayJumpTo(Dec, S, Matches))
        return false;
      for (size_t I = 0; I + 4 <= S.Data.size(); ++I) {
        if (!(S.Data[I] & 1))
          continue;
        const auto Address =
            llvm::support::endian::read32le(S.Data.data() + I) - 1;
        if (Matches(Address))
          return false;
        if (Address > Sites.rbegin()->first ||
            !Img.hasExecutableCodeOwnerRange(Address, 2))
          continue;
        const auto *P = Img.readVA(Address, 2);
        if (P &&
            isStrictPrologueWordARM(llvm::support::endian::read16le(P), true))
          Anchor(Address);
      }
    }
  }
  std::map<va_t, std::vector<va_t>> Frames;
  va_t Owner = InvalidVA;
  for (auto &[VA, At] : Sites) {
    if (At.Entry != InvalidVA)
      Owner = At.Entry;
    if (Owner == InvalidVA ||
        VA - Owner >= ::neverd::limits::pipeline::kSourceCallerFrameBytes ||
        Img.functionHasBytePatch(Owner) ||
        Img.instructionModeAt(Owner) != InstructionMode::Thumb ||
        !Img.hasExecutableCodeOwnerRange(Owner, VA - Owner + Width))
      return false;
    At.Entry = Owner;
    Frames[Owner].push_back(VA);
    if (Frames.size() > Budget.Frames)
      return false;
  }

  Budget.Frames -= Frames.size();
  CFGBuilder Builder;
  for (const auto &[Address, Calls] : Frames) {
    const auto F = Builder.buildIntegerFrameProof(Img, Dec, Address, "");
    if (F.AnalysisOnly || !F.hasCompleteLiftCoverage() ||
        (CheckEscapes && !F.UnsafeIndirectBranchAddresses.empty()))
      return false;
    for (const auto &B : F.Blocks) {
      const auto Size = B.EndAddr - B.StartAddr;
      if (Size > Budget.Bytes ||
          (CheckEscapes && Img.hasBytePatchIn(B.StartAddr, Size)))
        return false;
      Budget.Bytes -= Size;
      auto It = Sites.lower_bound(B.StartAddr);
      if (It == Sites.end() || It->first >= B.EndAddr)
        continue;
      for (const auto &[I, Op] : llvm::enumerate(B.Ops)) {
        if (Op.Opcode != NdOp::CALL)
          continue;
        auto Pos = Sites.find(Op.Addr);
        if (Pos == Sites.end())
          continue;
        auto &At = Pos->second;
        if (At.Entry != Address || At.Found || !Op.NumInputs ||
            !Op.Inputs[0].isConst() || Op.Inputs[0].Offset != At.Target ||
            !B.ExceptionalPreds.empty())
          return false;
        At.Found = true;
        Visit(At.Target, F, B, I);
      }
    }
    for (va_t Call : Calls)
      if (!Sites.at(Call).Found)
        return false;
  }
  return true;
}

bool overlapsResult(const NdVar &V, uint64_t Reg) {
  return V.isReg() && V.Offset < Reg + 4 && V.Offset + V.Size > Reg;
}

// A word that reaches an epilogue is not yet dead: every caller of this
// frame must also discard it. Stop at the first read, including a narrow
// one. In particular, a call can implicitly consume R0 as an argument.
enum class ThumbUse { Replaced, Returned, Read };
ThumbUse followThumbResult(const LowFunc &F, const LowBlock &Site, size_t Call,
                           uint64_t Reg) {
  std::vector<std::pair<const LowBlock *, size_t>> Work{{&Site, Call + 1}};
  std::set<int> Visited;
  bool Returns = false, Replaced = false;
  while (!Work.empty()) {
    const auto [B, Start] = Work.back();
    Work.pop_back();
    if (!B->ExceptionalSuccs.empty() || !B->ExceptionalPreds.empty())
      return ThumbUse::Read;
    bool Done = false;
    for (const auto &Op : llvm::ArrayRef(B->Ops).drop_front(Start)) {
      for (unsigned J = 0; J < Op.NumInputs; ++J)
        if (overlapsResult(Op.Inputs[J], Reg))
          return ThumbUse::Read;
      switch (Op.Opcode) {
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::INDIR_BR:
        return ThumbUse::Read;
      case NdOp::INTRINSIC:
        // An MSR has only its explicit register input. In particular
        // the restoration of an interrupt mask need not touch R0.
        if (Op.NumInputs != 3 || !Op.Inputs[0].isConst() ||
            static_cast<Intrinsic>(Op.Inputs[0].Offset) != Intrinsic::ArmMsr)
          return ThumbUse::Read;
        break;
      case NdOp::RETURN:
        if (&Op != &B->Ops.back() || !B->Succs.empty())
          return ThumbUse::Read;
        Returns = true;
        Done = true;
        break;
      default:
        break;
      }
      if (overlapsResult(Op.Output, Reg)) {
        if (Op.Output.Offset != Reg || Op.Output.Size != 4)
          return ThumbUse::Read;
        Replaced = true;
        Done = true;
        break;
      }
    }
    if (Done)
      continue;
    if (B->Succs.empty() || B->Succs.size() > 2)
      return ThumbUse::Read;
    for (auto S : B->Succs) {
      if (static_cast<size_t>(S) >= F.Blocks.size())
        return ThumbUse::Read;
      if (Visited.insert(S).second)
        Work.emplace_back(&F.Blocks[S], 0);
    }
  }
  if (Returns)
    return ThumbUse::Returned;
  return Replaced ? ThumbUse::Replaced : ThumbUse::Read;
}

// Find an actual replacement before any explicit or implicit use. A
// second call or a block boundary is not evidence of a dead result.
bool replacesThumbWord(llvm::ArrayRef<LowOp> Tail, uint64_t Reg) {
  for (const auto &O : Tail) {
    switch (O.Opcode) {
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
    case NdOp::INTRINSIC:
    case NdOp::RETURN:
    case NdOp::BRANCH:
    case NdOp::COND_BR:
    case NdOp::INDIR_BR:
      return false;
    default:
      break;
    }
    for (unsigned I = 0; I < O.NumInputs; ++I)
      if (overlapsResult(O.Inputs[I], Reg))
        return false;
    if (overlapsResult(O.Output, Reg))
      return O.Output.Offset == Reg && O.Output.Size == 4;
  }
  return false;
}

// A callee which happens to preserve R0 and write to some other object
// is not a stream step. Follow the last store address in the entry block
// through exact word copies, constant offsets and preserved registers.
bool storesThroughFirstWord(const LowBlock &B, const TargetRegInfo &TRI,
                            BinaryFormat Format) {
  auto Ops = llvm::ArrayRef(B.Ops);
  while (!Ops.empty() && Ops.back().Opcode != NdOp::STORE)
    Ops = Ops.drop_back();
  if (Ops.empty() || Ops.back().NumInputs != 2)
    return false;
  NdVar Value = Ops.back().Inputs[0];
  for (auto &O : llvm::reverse(Ops.drop_back())) {
    if (Value.Size != 4 || (!Value.isReg() && !Value.isTemp()))
      return false;
    if (Value.isReg() && Value.Offset == TRI.IntReturnReg)
      return true;
    if (O.Opcode == NdOp::CALL) {
      if (!Value.isReg() ||
          !TRI.isCallPreserved(Value.Offset, Value.Size, Format))
        return false;
      continue;
    }
    if (O.Output.Space != Value.Space || O.Output.Offset != Value.Offset)
      continue;
    if (O.Output.Size != Value.Size)
      return false;
    if ((O.Opcode == NdOp::COPY && O.NumInputs == 1) ||
        ((O.Opcode == NdOp::INT_ADD || O.Opcode == NdOp::INT_SUB) &&
         O.NumInputs == 2 && O.Inputs[1].isConst()))
      Value = O.Inputs[0];
    else
      return false;
  }
  return Value.Size == 4 && Value.isReg() && Value.Offset == TRI.IntReturnReg;
}

// A BL has an ABI result even where the body never writes R0. Follow
// only direct edges with complete local decode, including the calls of
// the step. A cycle or incomplete call graph leaves the word unknown.
bool preservesStreamAddress(const BinaryImage &Img,
                            const PipelineResult &Result, va_t Step,
                            Decoder &Dec, CFGBuilder &Builder, size_t &Frames,
                            size_t &Bytes) {
  const auto Reg = getTargetRegInfo(Img.Arch).IntReturnReg;
  std::map<va_t, bool> Done;

  auto Visit = [&](auto &&Self, va_t At) -> bool {
    auto [It, New] = Done.try_emplace(At, false);
    if (!New)
      return It->second;
    if (!Frames || !Bytes ||
        Img.instructionModeAt(At) != InstructionMode::Thumb ||
        !Img.hasExecutableCodeOwnerRange(At, 2) || Img.findExportAt(At) ||
        Img.findImportAt(At) || Img.findImportStubAt(At) ||
        Img.functionHasBytePatch(At) || Result.CallUserPrototypes.count(At) ||
        Result.CallPrototypeArguments.count(At))
      return false;
    --Frames;
    const auto F = Builder.buildIntegerFrameProof(Img, Dec, At, "");
    if (F.AnalysisOnly || !F.hasCompleteLiftCoverage() ||
        !F.UnsafeIndirectBranchAddresses.empty())
      return false;
    if (At == Step &&
        (F.Blocks.empty() ||
         !storesThroughFirstWord(F.Blocks.front(), getTargetRegInfo(Img.Arch),
                                 Img.abiFormat())))
      return false;
    bool Returns = false;
    for (const auto &B : F.Blocks) {
      const auto Size = B.EndAddr - B.StartAddr;
      if (Size > Bytes || !B.ExceptionalSuccs.empty() ||
          !B.ExceptionalPreds.empty() || Img.hasBytePatchIn(B.StartAddr, Size))
        return false;
      Bytes -= Size;
      if (B.Succs.empty()) {
        if (B.Ops.empty() || B.Ops.back().Opcode != NdOp::RETURN)
          return false;
        Returns = true;
      }
      for (const auto &O : B.Ops) {
        if (O.Opcode == NdOp::CALL) {
          if (!O.NumInputs || !O.Inputs[0].isConst() ||
              !Self(Self, O.Inputs[0].Offset))
            return false;
          continue;
        }
        if (O.Opcode == NdOp::INTRINSIC || O.Opcode == NdOp::INDIR_CALL ||
            O.Opcode == NdOp::INDIR_BR || overlapsResult(O.Output, Reg))
          return false;
      }
    }
    It->second = Returns;
    return Returns;
  };
  return Visit(Visit, Step);
}
} // namespace

bool visitDirectThumbCalls(
    const BinaryImage &Img, llvm::function_ref<bool(va_t)> Matches,
    llvm::function_ref<void(va_t, const LowBlock &, size_t)> Visit) {
  CallerBudget Budget;
  return scanThumbCalls(
      Img, Matches,
      [&](va_t Target, const LowFunc &, const LowBlock &B, size_t Index) {
        Visit(Target, B, Index);
      },
      Budget, /*CheckEscapes=*/false);
}

bool thumbCallersDiscardResult(const BinaryImage &Img,
                               const PipelineResult &Result,
                               const DebugContext *Dbg,
                               const std::set<va_t> &Entries) {
  CallerBudget Budget;
  const auto Reg = getTargetRegInfo(Img.Arch).IntReturnReg;
  std::set<va_t> Targets = Entries, Visited;
  while (!Targets.empty()) {
    for (auto T : Targets) {
      if (!Visited.insert(T).second || T == (Img.Entry & ~va_t(1)) ||
          Img.findExportAt(T) || Img.findImportAt(T) ||
          Img.findImportStubAt(T) || Img.functionHasBytePatch(T) ||
          Result.CallUserPrototypes.count(T) ||
          Result.CallPrototypeArguments.count(T))
        return false;
      if (Dbg)
        if (const auto D = Dbg->resolveFunction(T);
            D && D->enteredAt(T) && D->ReturnType)
          return false;
    }
    std::set<va_t> Next, Seen;
    bool Discarded = true;
    const bool Complete = scanThumbCalls(
        Img, [&](va_t X) { return Targets.count(X) != 0; },
        [&](va_t Target, const LowFunc &F, const LowBlock &B, size_t I) {
          Seen.insert(Target);
          if (!Discarded)
            return;
          switch (followThumbResult(F, B, I, Reg)) {
          case ThumbUse::Read:
            Discarded = false;
            break;
          case ThumbUse::Returned:
            Next.insert(F.Entry);
            break;
          case ThumbUse::Replaced:
            break;
          }
        },
        Budget, /*CheckEscapes=*/true);
    if (!Complete || !Discarded || Seen != Targets)
      return false;
    Targets = std::move(Next);
  }
  return true;
}

// Check the callee too. A matching literal near a store is not evidence
// that the first argument actually packs an address and a bit number.
static bool splitsBankAndBit(const LowBlock &B, uint64_t Reg, unsigned Mask) {
  const LowOp *Bank = nullptr, *Index = nullptr, *Prev = nullptr;
  for (const auto &O : B.Ops) {
    if ((Bank && O.Output == Bank->Output) ||
        (Index && O.Output == Index->Output) || overlapsResult(O.Output, Reg) ||
        O.Opcode == NdOp::CALL || O.Opcode == NdOp::INDIR_CALL ||
        O.Opcode == NdOp::INTRINSIC)
      return false;
    if (O.Opcode == NdOp::INT_AND && O.NumInputs == 2 && O.Output.isReg() &&
        O.Output.Size == 4 && O.Inputs[0].isReg() &&
        O.Inputs[0].Offset == Reg && O.Inputs[0].Size == 4) {
      const auto &M = O.Inputs[1];
      if (M.isConst() && M.Offset == Mask)
        Index = &O;
      if (M.isTemp() && Prev && Prev->Addr == O.Addr && Prev->Output == M &&
          Prev->Opcode == NdOp::INT_NOT && Prev->NumInputs == 1 &&
          Prev->Inputs[0].isConst() && Prev->Inputs[0].Offset == Mask)
        Bank = &O;
      if (Bank && Index)
        return Bank->Output != Index->Output;
    }
    Prev = &O;
  }
  return false;
}

std::set<va_t>
discardedThumbSetups(const BinaryImage &Img, const PipelineResult &Result,
                     const DebugContext *Dbg,
                     const std::map<va_t, ThumbBankSelector> &Setups) {
  CallerBudget Budget;
  std::set<va_t> Candidates;
  std::map<std::pair<va_t, unsigned>, bool> Splits;
  Decoder Dec;
  if (!Dec.init(Img))
    return {};
  Dec.readsWholeFunctions();
  CFGBuilder Builder;
  for (const auto &[Entry, Selector] : Setups) {
    const auto [Step, Mask] = Selector;
    auto [It, New] = Splits.try_emplace({Step, Mask}, false);
    if (!New) {
      if (It->second)
        Candidates.insert(Entry);
      continue;
    }
    if (!Budget.Frames || !Budget.Bytes)
      break;
    if (Img.instructionModeAt(Step) != InstructionMode::Thumb ||
        !Img.hasExecutableCodeOwnerRange(Step, 2) || Img.findImportAt(Step) ||
        Img.functionHasBytePatch(Step) || Img.findImportStubAt(Step) ||
        Result.CallUserPrototypes.count(Step) ||
        Result.CallPrototypeArguments.count(Step))
      continue;
    --Budget.Frames;
    const auto F = Builder.buildIntegerFrameProof(Img, Dec, Step, "");
    if (F.AnalysisOnly || F.Blocks.empty() || !F.hasCompleteLiftCoverage() ||
        !F.UnsafeIndirectBranchAddresses.empty())
      continue;
    const auto &B = F.Blocks.front();
    const auto Size = B.EndAddr - B.StartAddr;
    if (Size > Budget.Bytes)
      break;
    Budget.Bytes -= Size;
    if (B.StartAddr == Step && B.Preds.empty() && B.ExceptionalPreds.empty() &&
        splitsBankAndBit(B, getTargetRegInfo(Img.Arch).IntReturnReg, Mask)) {
      It->second = true;
      Candidates.insert(Entry);
    }
  }
  if (!Candidates.empty() &&
      thumbCallersDiscardResult(Img, Result, Dbg, Candidates))
    return Candidates;
  return {};
}

std::set<va_t>
discardedThumbStreamResults(const BinaryImage &Img,
                            const PipelineResult &Result,
                            const std::map<va_t, va_t> &Actions) {
  std::map<va_t, bool> Dropped;
  const auto Reg = getTargetRegInfo(Img.Arch).IntReturnReg;
  bool Complete = visitDirectThumbCalls(
      Img, [&](va_t A) { return Actions.count(A) != 0; },
      [&](va_t Target, const LowBlock &B, size_t I) {
        bool OK =
            replacesThumbWord(llvm::ArrayRef(B.Ops).drop_front(I + 1), Reg);
        Dropped.try_emplace(Target, true).first->second &= OK;
      });
  if (!Complete ||
      llvm::none_of(Dropped, [](const auto &D) { return D.second; }))
    return {};
  // A stored Thumb code pointer leaves an uninspected way to call the
  // function. Treat the bit pattern as a veto, never as a confirmed call.
  size_t Left = ::neverd::limits::pipeline::kSourceCallerScanBytes;
  for (const auto &S : Img.Segments) {
    if (S.Data.size() > Left)
      return {};
    Left -= S.Data.size();
    for (size_t I = 0; I + 4 <= S.Data.size(); ++I) {
      if (!(S.Data[I] & 1))
        continue;
      auto Entry = llvm::support::endian::read32le(S.Data.data() + I) - 1;
      if (Entry >= Actions.begin()->first && Entry <= Actions.rbegin()->first)
        Dropped.erase(Entry);
    }
  }
  if (Dropped.empty())
    return {};

  Decoder Dec;
  if (!Dec.init(Img))
    return {};
  Dec.readsWholeFunctions();
  CFGBuilder Builder;
  std::set<va_t> Accepted;
  size_t Frames = ::neverd::limits::pipeline::kSourceCallerFrames;
  size_t Bytes = ::neverd::limits::pipeline::kSourceCallerFrameBytes;
  for (const auto &[Target, Unused] : Dropped)
    if (Unused && preservesStreamAddress(Img, Result, Actions.at(Target), Dec,
                                         Builder, Frames, Bytes))
      Accepted.insert(Target);
  return Accepted;
}

} // namespace neverd::pipeline_detail
