//===- X64GoClockStack.cpp - Space for the Go clock switch ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bound the local arm of a Linux/amd64 Go clock call that may run on g0.
///
//===----------------------------------------------------------------------===//

#include "X64GoClockStack.h"

#include "../abi/MedABIPassDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"

#include <utility>

namespace neverd::x64_go_clock {
namespace {
bool charge(size_t &Remaining, size_t Count) {
  if (Count > Remaining) {
    Remaining = 0;
    return false;
  }
  Remaining -= Count;
  return true;
}

// A Linux/amd64 Go clock wrapper can enter the vDSO on either the current
// stack or g0's. Authenticate the original indirect call independently of
// the default MedOp register contract. The two incoming stack values must
// still be the ones selected by the g == m.curg diamond in the current SSA.
bool clockCall(const MedFunc &Func, const LowFunc *Source,
               const BinaryImage &Image, const MedOp &Call, size_t &Remaining) {
  if (!Source || Image.Arch != Arch::X64 || Image.Format != BinaryFormat::ELF ||
      !Image.ExceptionMetadata.GoModule ||
      !Image.ExceptionMetadata.GoModule->StackArguments || Func.SkippedSSA ||
      Source->Entry != Func.Entry || !Source->hasCompleteLiftCoverage() ||
      Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
      Call.RegisterContract != CallRegisterContract::Platform ||
      Call.OriginSeq < 0 || !isGoCode(Image, Func.Entry))
    return false;
  const auto OtherRoot = [&](va_t Root) { return Root != Func.Entry; };
  if (llvm::any_of(Source->ModuleAnalysisRoots, OtherRoot) ||
      llvm::any_of(Source->OrdinaryModuleAnalysisRoots, OtherRoot) ||
      llvm::any_of(Func.ModuleAnalysisRoots, OtherRoot))
    return false;
  std::optional<std::pair<size_t, size_t>> Match;
  for (const auto &[I, Block] : llvm::enumerate(Source->Blocks)) {
    if (!charge(Remaining, 1) || !charge(Remaining, Block.Ops.size()))
      return false;
    for (const auto &[J, Op] : llvm::enumerate(Block.Ops))
      if (Op.Addr == Call.Addr && Op.Seq == Call.OriginSeq &&
          Op.Opcode == Call.Opcode) {
        if (Match)
          return false;
        Match.emplace(I, J);
      }
  }
  return Match && goAssemblyCallsPlatformCode(Image, Func.Entry, Source->Blocks,
                                              Match->first, Match->second);
}

} // namespace

// This is a storage requirement for the local arm alone. Neither the
// selected SP nor its aligned value has a constant entry-relative offset.
std::optional<int64_t> frameBytes(const MedFunc &Func, const LowFunc *Source,
                                  const BinaryImage &Image, const MedOp &Call,
                                  const MedVar &SP, size_t &Remaining) {
  if (!clockCall(Func, Source, Image, Call, Remaining))
    return {};
  for (const auto &B : Func.Blocks)
    if (!charge(Remaining, B.Ops.size()) || !charge(Remaining, B.Phis.size()) ||
        !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
        (B.Preds.empty() && !B.isFunctionEntry(Func.Entry)))
      return {};
  constexpr unsigned Word = sizeof(uint64_t), Alignment = 2 * Word;
  constexpr unsigned TimeBytes = 2 * Word;
  // Field positions in the supported legacy runtime layout, in words.
  constexpr uint64_t GoM = 6 * Word, SchedSP = 7 * Word, CurrentG = 24 * Word;
  MedDefSiteIndex Defs(Func);
  const auto IsSP = [](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == x86reg::RSP && V.Size == Word;
  };
  const auto IsImm = [](const MedVar &V, uint64_t N) {
    return V.isConst() && V.Size == Word && V.ConstVal == N;
  };
  const auto Def = [&](const MedVar &V, NdOp Code, unsigned Inputs,
                       NdMemoryAddressSpace Space =
                           NdMemoryAddressSpace::Default) -> const MedOp * {
    const auto Site = Defs.find(V);
    const auto *Op = Site.Op;
    if ((V.Kind != MedVar::Reg && V.Kind != MedVar::Temp) || V.Size != Word ||
        Site.Ambiguous || !Op || Op->Dead || Op->Opcode != Code ||
        Op->NumInputs != Inputs || Op->Output.Size != Word ||
        Op->MemoryOrdering != NdMemoryOrdering::None ||
        Op->MemoryAddressSpace != Space ||
        (V.Kind == MedVar::Reg && V.RegOff != Op->Output.RegOff))
      return nullptr;
    return Op;
  };
  const auto *Mask = Def(SP, NdOp::INT_AND, 2);
  if (!IsSP(SP) || !Mask || !IsSP(Mask->Inputs[0]) ||
      !IsImm(Mask->Inputs[1], -uint64_t(Alignment)))
    return {};
  const auto *Sub = Def(Mask->Inputs[0], NdOp::INT_SUB, 2);
  if (!Sub || !IsSP(Sub->Inputs[0]) || !IsImm(Sub->Inputs[1], TimeBytes))
    return {};
  const auto Join = Defs.find(Sub->Inputs[0]);
  if (!Join.Block || !Join.Phi || Join.Ambiguous || !IsSP(Join.Phi->Output) ||
      Join.Phi->ExceptionalEntry || Join.Phi->Args.size() != 2 ||
      Join.Block->Preds.size() != 2 || Defs.find(SP).Block != Join.Block ||
      Defs.find(Mask->Inputs[0]).Block != Join.Block)
    return {};
  const MedBlock *Entry = nullptr, *Switch = nullptr;
  const MedOp *SetSP = nullptr;
  std::optional<int64_t> Local;
  for (const auto &[Pred, V] : Join.Phi->Args) {
    const auto Site = Defs.find(V);
    if (!IsSP(V) || !Site.Block || !Site.Op || Site.Op->Dead ||
        Site.Ambiguous || Site.Block->Id != Pred ||
        !llvm::is_contained(Join.Block->Preds, Pred))
      return {};
    if (Site.Block->isFunctionEntry(Func.Entry)) {
      Entry = Site.Block;
      Local = Defs.entryStackOffset(V, Image.Arch, Image.abiFormat(),
                                    Func.EntryKind);
    } else {
      Switch = Site.Block;
      SetSP = Def(V, NdOp::COPY, 1);
    }
  }
  if (!Entry || !Switch || !SetSP || !Local || *Local > 0 ||
      *Local < -limits::ir::kSourceStackFrameMaxFrame + TimeBytes + Alignment -
                   1 + Word ||
      !Entry->Preds.empty() || Entry->Succs.size() != 2 || Entry->Ops.empty() ||
      !llvm::is_contained(Entry->Succs, Switch->Id) ||
      !llvm::is_contained(Entry->Succs, Join.Block->Id) ||
      Switch->Preds.size() != 1 || Switch->Preds.front() != Entry->Id ||
      Switch->Succs.size() != 1 || Switch->Succs.front() != Join.Block->Id)
    return {};
  // g0.sched.sp is read through m.g0 on the fall-through edge. Require the
  // same m and g as in the comparison, including the TLS address space.
  const auto FieldBase = [&](const MedVar &Value,
                             uint64_t Offset) -> const MedVar * {
    const auto *Load = Def(Value, NdOp::LOAD, 1);
    if (!Load)
      return nullptr;
    const auto *Add = Def(Load->Inputs[0], NdOp::INT_ADD, 2);
    return Add && IsImm(Add->Inputs[1], Offset) ? &Add->Inputs[0] : nullptr;
  };
  const auto *G0 = FieldBase(SetSP->Inputs[0], SchedSP);
  const auto *GetG0 = G0 ? Def(*G0, NdOp::LOAD, 1) : nullptr;
  if (!GetG0 || Defs.find(*G0).Block != Switch ||
      Defs.find(SetSP->Inputs[0]).Block != Switch)
    return {};
  const auto &M = GetG0->Inputs[0];
  const auto *G = FieldBase(M, GoM);
  const auto *TLS =
      G ? Def(*G, NdOp::LOAD, 1, NdMemoryAddressSpace::X86FS) : nullptr;
  if (!TLS || !IsImm(TLS->Inputs[0], -uint64_t(Word)) ||
      Defs.find(M).Block != Entry || Defs.find(*G).Block != Entry)
    return {};
  const auto &Branch = Entry->Ops.back();
  if (Branch.Dead || Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
      Branch.Inputs[1].Size != 1 ||
      !IsImm(Branch.Inputs[0], Join.Block->StartAddr))
    return {};
  const auto Test = Defs.find(Branch.Inputs[1]);
  if (Test.Block != Entry || !Test.Op || Test.Ambiguous || Test.Op->Dead ||
      Test.Op->Output.Size != 1 || Test.Op->Opcode != NdOp::INT_NOTEQUAL ||
      Test.Op->NumInputs != 2 || Test.Op->Inputs[0] != *G ||
      Test.Op->Inputs[0].Size != Word)
    return {};
  const auto *Owner = FieldBase(Test.Op->Inputs[1], CurrentG);
  if (!Owner || *Owner != M || Owner->Size != Word)
    return {};
  return -*Local + TimeBytes + (Alignment - 1) + Word;
}

} // namespace neverd::x64_go_clock
