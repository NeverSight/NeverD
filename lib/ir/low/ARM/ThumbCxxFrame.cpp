//===- ThumbCxxFrame.cpp - Microsoft Thumb catch continuations ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A Thumb catch either loads the resume PC out of a literal pool or
/// constructs it with MOVW/MOVT. Neither a relocation nor a constant alone
/// proves that this is what reaches the dispatcher.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/ThumbCxxFrame.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/SEHArm32Cookie.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARMFH3Frame.h"
#include "neverd/object/COFFThumbMove.h"
#include "neverd/support/BinaryEncoding.h"

#include <cstdint>
#include <set>
#include <tuple>
#include <utility>

namespace neverd {

namespace {

constexpr auto Word = sizeof(uint32_t);
constexpr auto Half = sizeof(uint16_t);

// Called at the instruction writing R0, with its predecessor still in
// the block. Never join MOVT to MOVW across an alternate entry.
std::optional<va_t> resumeAddress(const BinaryImage &Image, const LowBlock &B,
                                  size_t I) {
  const auto &A = B.InstructionBoundaries[I];
  const auto *Code = Image.readVA(A.Address, A.Size);
  if (!Code || A.Control != LowInstructionControl::None)
    return {};
  uint32_t Tagged;
  if (A.Size == Half) {
    const uint16_t Ldr = readLE<uint16_t>(Code);
    if ((Ldr & 0xff00) != 0x4800) // LDR R0,[PC,#imm]
      return {};
    const va_t Slot =
        ((A.Address + Word) & ~va_t(Word - 1)) + (Ldr & 0xffu) * Word;
    const auto *S = Image.getSegmentFor(Slot);
    const auto *Value = Image.readVA(Slot, Word);
    if (!Value || !S || !S->isReadable() || S->isWritable() ||
        !S->contains(Slot + Word - 1) || Image.hasBytePatchIn(Slot, Word))
      return {};
    Tagged = readLE<uint32_t>(Value);
    const auto It = Image.CodeAddressRelocOperands.find(Slot);
    if (It == Image.CodeAddressRelocOperands.end() ||
        It->second.Width != Word || It->second.PCRelativeFromInstructionEnd ||
        It->second.EncodedValue != Tagged || It->second.TargetVA != Tagged)
      return {};
  } else {
    if (!I || A.Size != COFFThumbMove::TopOffset)
      return {};
    const auto &Low = B.InstructionBoundaries[I - 1];
    if (Low.Size != COFFThumbMove::TopOffset ||
        Low.Address + Low.Size != A.Address ||
        Low.Control != LowInstructionControl::None)
      return {};
    const auto *Pair = Image.readVA(Low.Address, COFFThumbMove::Size);
    const auto Move = Pair ? COFFThumbMove::read(Pair) : std::nullopt;
    const auto It = Image.InstructionPageAddressFragments.find(A.Address);
    if (!Move || Move->Register != 0 ||
        It == Image.InstructionPageAddressFragments.end() ||
        It->second.TargetVA != Move->Value)
      return {};
    Tagged = Move->Value;
  }
  if (!(Tagged & 1) ||
      Image.instructionModeAt(Tagged - 1) != InstructionMode::Thumb ||
      !Image.isCodeRange(Tagged - 1, Half))
    return {};
  return Tagged - 1;
}

} // namespace

std::optional<va_t> thumbCatchTarget(const BinaryImage &Image, const LowFunc &F,
                                     const LowBlock &Exit, size_t &Remaining) {
  if (Image.Arch != Arch::ARM || !Image.isCOFF() || Image.IsRelocatable ||
      !F.ExceptionMetadata || !F.ExceptionMetadata->Cxx ||
      !F.ExceptionMetadata->Cxx->IsCatchFunclet ||
      !F.hasCompleteLiftCoverage() || !Exit.Succs.empty() || Exit.Ops.empty())
    return {};
  const auto &Range = F.ExceptionMetadata->CodeRange;
  const auto &Ret = Exit.Ops.back();
  const auto *End = Image.readVA(Ret.Addr, Half);
  if (!End || Ret.Opcode != NdOp::RETURN || Ret.NumInputs != 1 ||
      Ret.Addr + Half != Exit.EndAddr)
    return {};
  const auto Return = readLE<uint16_t>(End);
  if (Return == 0x4770) { // BX LR
    if (Ret.Inputs[0] != NdVar::reg(armreg::LR, Word))
      return {};
  } else { // PUSH {R4,LR} ... POP {R4,PC}
    const auto *Begin = Image.readVA(F.Entry, Half);
    if (!Begin || Return != 0xbd10 || readLE<uint16_t>(Begin) != 0xb510 ||
        Ret.Inputs[0] != NdVar::reg(armreg::PC, Word))
      return {};
  }
  const auto R0 = NdVar::reg(armreg::R0, Word);
  const LowBlock *B = &Exit;
  for (;;) {
    if (!Remaining || !B->ExceptionalPreds.empty() ||
        B->InstructionBoundaries.empty() || B->StartAddr < Range.Begin ||
        B->EndAddr > Range.End || B->StartAddr >= B->EndAddr ||
        Image.hasBytePatchIn(B->StartAddr, B->EndAddr - B->StartAddr))
      return {};
    --Remaining;
    va_t Next = B->EndAddr;
    size_t NextOp = B->Ops.size();
    for (size_t I = B->InstructionBoundaries.size(); I--;) {
      const auto &A = B->InstructionBoundaries[I];
      if (A.Size > Next - B->StartAddr || A.Address != Next - A.Size ||
          A.OpCount > NextOp || A.FirstOp != NextOp - A.OpCount ||
          A.OpCount >= Remaining ||
          (A.Control != LowInstructionControl::None &&
           (A.Control != LowInstructionControl::Return ||
            A.Address != Ret.Addr)))
        return {};
      Remaining -= A.OpCount + 1;
      Next = A.Address;
      bool Writes = false;
      while (NextOp > A.FirstOp) {
        const auto &O = B->Ops[--NextOp];
        if (O.Addr != A.Address || O.Opcode == NdOp::CALL ||
            O.Opcode == NdOp::INDIR_CALL || O.Opcode == NdOp::INTRINSIC)
          return {};
        if (O.Output.isReg() && O.Output.Offset == R0.Offset) {
          if (Writes || O.Output != R0)
            return {};
          Writes = true;
        }
        for (unsigned J = 0; J < O.NumInputs; ++J)
          if (O.Inputs[J].isReg() && O.Inputs[J].Offset == R0.Offset && !Writes)
            return {};
      }
      if (Writes)
        return resumeAddress(Image, *B, I);
    }
    if (Next != B->StartAddr || NextOp || B->Preds.size() != 1 ||
        size_t(B->Preds.front()) >= F.Blocks.size())
      return {};
    // An exceptional exit leaves the chain. Only an additional entry
    // could supply another reaching R0 to this ordinary return.
    const auto &Pred = F.Blocks[B->Preds.front()];
    if (Pred.Id != B->Preds.front() || Pred.EndAddr != B->StartAddr ||
        Pred.Succs.size() != 1 || Pred.Succs.front() != B->Id)
      return {};
    B = &Pred;
  }
}

namespace {

using Role = ThumbCxxFrame::Role;
using Occurrence = std::tuple<va_t, va_t, int, va_t>;

// The raw transfer remains a BX or a POP. Validate the reaching
// definition again against the fixed point that added the resume roots.
bool collectResumes(const BinaryImage &Image, const LowFunc &F, Role Part,
                    const coff_loader::ThumbFH3Frame &Frame,
                    std::set<Occurrence> &Entries, std::set<Occurrence> &Exits,
                    size_t &Remaining) {
  if (!F.hasCompleteLiftCoverage() || F.Blocks.empty() || F.AnalysisOnly ||
      !F.UnsafeIndirectBranchAddresses.empty() ||
      !F.UnprovenReturnAddresses.empty() ||
      F.Blocks.front().StartAddr != F.Entry || !F.ExceptionMetadata ||
      !F.ExceptionMetadata->Cxx ||
      (Part == Role::Catch && !F.CxxContinuationExitAnalysisComplete))
    return false;
  std::set<va_t> Resumes;
  for (const auto &E : F.CxxContinuationEntries) {
    if (!Entries.emplace(E.SourceEntry, E.ReturnAddr, E.ReturnSeq, E.Target)
             .second)
      return false;
    Resumes.insert(E.Target);
  }
  std::map<std::pair<va_t, int>, va_t> Returns;
  for (const auto &E : F.CxxContinuationExits) {
    const auto Target = E.uniqueTarget();
    if (!Target || Part != Role::Catch ||
        !Returns.emplace(std::make_pair(E.ReturnAddr, E.ReturnSeq), *Target)
             .second)
      return false;
  }
  const auto &EH = *F.ExceptionMetadata;
  for (const auto &B : F.Blocks) {
    const bool Resume = Resumes.erase(B.StartAddr);
    // A shared entry would need the ABI registers on its ordinary path
    // too. Never install a new root in the middle of such a path.
    if (Resume && (!B.Preds.empty() || !B.ExceptionalPreds.empty()))
      return false;
    if (B.Ops.size() >= Remaining)
      return false;
    Remaining -= B.Ops.size() + 1;
    for (const auto &Op : B.Ops) {
      if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::INDIR_BR)
        return false;
      if (Op.Output.isReg() &&
          (Op.Output.Offset == armreg::R7 || Op.Output.Offset == armreg::SP)) {
        if (Part == Role::Catch) {
          if (Op.Output.Offset != armreg::SP ||
              (Op.Addr != F.Entry && (B.Ops.back().Opcode != NdOp::RETURN ||
                                      Op.Addr != B.Ops.back().Addr)))
            return false;
        } else if (Op.Addr >= F.Entry + EH.PrologueSize) {
          if (B.EndAddr != EH.CodeRange.End ||
              B.Ops.back().Opcode != NdOp::RETURN ||
              (Op.Addr != Frame.RestoreR7 &&
               (Op.Output.Offset != armreg::SP ||
                (Op.Addr != Frame.ReleaseStack &&
                 Op.Addr != EH.CodeRange.End - Word))))
            return false;
        }
      }
      if (Part != Role::Catch || Op.Opcode != NdOp::RETURN)
        continue;
      const auto It = Returns.find({Op.Addr, Op.Seq});
      if (It == Returns.end() || &Op != &B.Ops.back() ||
          thumbCatchTarget(Image, F, B, Remaining) != It->second ||
          !Exits.emplace(F.Entry, Op.Addr, Op.Seq, It->second).second)
        return false;
      Returns.erase(It);
    }
  }
  return Returns.empty() && Resumes.empty();
}

void seed(LowBlock &B, uint64_t Reg, uint64_t Base, uint32_t Bytes, int Seq) {
  LowOp Init;
  Init.Addr = B.StartAddr;
  Init.Seq = Seq;
  Init.Opcode = Bytes ? NdOp::INT_SUB : NdOp::COPY;
  Init.Output = NdVar::reg(Reg, Word);
  Init.addInput(NdVar::reg(Base, Word));
  if (Bytes)
    Init.addInput(NdVar::scalar(Bytes, Word));
  B.Ops.insert(B.Ops.begin(), Init);
  for (auto &Boundary : B.InstructionBoundaries)
    ++Boundary.FirstOp;
}

} // namespace

std::map<va_t, ThumbCxxFrame>
thumbCxxFrames(const BinaryImage &Image,
               const std::vector<LowFunc> &Functions) {
  std::map<va_t, ThumbCxxFrame> Result;
  std::map<va_t, const LowFunc *> Lifted;
  for (const auto &F : Functions)
    if (!Lifted.emplace(F.Entry, &F).second)
      return {};
  size_t Remaining = limits::kMaxSEHEstablisherFrameWork;
  for (const auto &F : Functions) {
    if (!F.ExceptionMetadata || !F.ExceptionMetadata->Cxx ||
        F.ExceptionMetadata->Cxx->IsCatchFunclet)
      continue;
    const auto &Parent = *F.ExceptionMetadata;
    const auto Frame = coff_loader::thumbFH3SourceFrame(Image, Parent);
    if (!Frame ||
        (Frame->SaveGuard && !seh_local_unwind::arm32CookieSites(Image, F)))
      continue;
    std::set<Occurrence> Entries, Exits;
    if (!collectResumes(Image, F, Role::Parent, *Frame, Entries, Exits,
                        Remaining))
      continue;
    std::map<va_t, ThumbCxxFrame> Group;
    Group.emplace(F.Entry, ThumbCxxFrame{Role::Parent, Frame->StackBytes,
                                         bool(Frame->SaveGuard)});
    bool Complete = true;
    for (const auto &Try : Parent.Cxx->TryBlocks) {
      const auto Catch = Try.Handlers.front().HandlerVA;
      const auto It = Lifted.find(Catch);
      if (It == Lifted.end() ||
          !collectResumes(Image, *It->second, Role::Catch, *Frame, Entries,
                          Exits, Remaining) ||
          !coff_loader::armFH3Parent(Image, *It->second->ExceptionMetadata)) {
        Complete = false;
        break;
      }
      Group.emplace(Catch,
                    ThumbCxxFrame{Role::Catch, Frame->StackBytes, false});
    }
    if (!Complete || Entries != Exits ||
        Entries.empty() != Parent.Cxx->TryBlocks.empty())
      continue;
    for (const auto &A : Parent.Cxx->UnwindMap) {
      if (A.Kind != CxxUnwindAction::ActionKind::Direct)
        continue;
      const auto It = Lifted.find(A.ActionVA);
      if (It == Lifted.end() || It->second->Blocks.empty() ||
          !It->second->hasCompleteLiftCoverage() || It->second->AnalysisOnly) {
        Complete = false;
        break;
      }
      Group.emplace(A.ActionVA, ThumbCxxFrame{Role::Cleanup, 0, false});
    }
    if (!Complete)
      continue;
    for (const auto &[Entry, Layout] : Group)
      if (const auto [It, Unique] = Result.emplace(Entry, Layout);
          !Unique &&
          (Layout.Kind != Role::Cleanup || It->second.Kind != Role::Cleanup))
        return {};
  }
  return Result;
}

void projectThumbCxxFrame(LowFunc &F, const ThumbCxxFrame &Frame) {
  if (Frame.Kind != Role::Parent)
    seed(F.Blocks.front(), armreg::R7, armreg::R1, Frame.StackBytes, -1);
  std::set<va_t> Resumes;
  for (const auto &E : F.CxxContinuationEntries)
    Resumes.insert(E.Target);
  std::map<std::pair<va_t, int>, va_t> Returns;
  for (const auto &E : F.CxxContinuationExits)
    if (const auto Target = E.uniqueTarget())
      Returns.emplace(std::make_pair(E.ReturnAddr, E.ReturnSeq), *Target);
  for (auto &B : F.Blocks) {
    if (Resumes.count(B.StartAddr)) {
      // Prepend R7 last so it reads the unadjusted entry SP. A local catch
      // instead restores its saved R4/LR pair above a private two-word stack.
      const bool Parent = Frame.Kind == Role::Parent;
      seed(B, armreg::SP, armreg::SP, Parent ? Frame.StackBytes : 2 * Word, -1);
      seed(B, armreg::R7, Parent ? armreg::SP : armreg::R1, Frame.StackBytes,
           -2);
    }
    if (B.Ops.empty() || B.Ops.back().Opcode != NdOp::RETURN)
      continue;
    auto &Op = B.Ops.back();
    const auto It = Returns.find({Op.Addr, Op.Seq});
    if (It == Returns.end())
      continue;
    Op.Inputs[0] = NdVar::codeAddress(It->second, Word);
    // An immediately preceding LDR R0 may have been folded from a
    // literal pool. Retain its exact dataflow with the same numeric token
    // as the return. Its odd address has no code symbol in the new module.
    for (size_t I = 1; I < B.Ops.size(); ++I) {
      const auto &Copy = B.Ops[I];
      auto &Literal = B.Ops[I - 1];
      if (Copy.Addr + Half != Op.Addr || Literal.Addr != Copy.Addr ||
          Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
          Copy.Output != NdVar::reg(armreg::R0, Word) ||
          !Copy.Inputs[0].isTemp() || Copy.Inputs[0] != Literal.Output ||
          Literal.Opcode != NdOp::COPY || Literal.NumInputs != 1 ||
          !Literal.Inputs[0].isConst() || Literal.Inputs[0].Size != Word ||
          Literal.Inputs[0].Offset != (It->second | 1))
        continue;
      Literal.Inputs[0] = NdVar::scalar(It->second, Word);
    }
  }
}

} // namespace neverd
