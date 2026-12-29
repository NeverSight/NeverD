//===- ARM64CxxFrame.cpp - Frame at a Windows catch return ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A direct catch continuation bypasses the normal predecessor's register
/// copies. Check the original parent instructions and every ordinary path
/// before giving a shared epilogue the unwinder's stack coordinates.
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/AArch64/ARM64CxxFrame.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARM64CxxCatch.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <vector>

namespace neverd {
namespace {

struct FrameSites {
  va_t SetFP;
  va_t Restore;
  va_t Return;
};

/// A resume must reload a local in this allocation. A load of any part
/// of a register save would observe the ordinary incoming registers
/// rather than the result the handler left in the parent frame.
bool localLoad(uint32_t Load, uint32_t Offset, uint32_t Size,
               const std::vector<bool> &Saved) {
  const uint32_t Width = (Load & (1U << 30)) ? 8 : 4;
  int64_t Slot = Offset;
  // LDR (scaled) or LDUR (unscaled signed), X29 base, volatile result.
  if ((Load & 31) >= 18)
    return false;
  if ((Load & 0xbfc003e0U) == 0xb94003a0U)
    Slot += ((Load >> 10) & 0xfff) * Width;
  else if ((Load & 0xbfe00fe0U) == 0xb84003a0U)
    Slot += llvm::SignExtend64<9>(Load >> 12);
  else
    return false;
  if (Slot < 0 || Slot + Width > Size)
    return false;
  for (uint32_t I = 0; I < Width; ++I)
    if (Saved[Slot + I])
      return false;
  return true;
}

/// Unwind codes describe the prologue backwards. Match each save with
/// its restore in the same order at the unique return. SP is fixed by
/// the first instruction, X29 by the last one in the prologue.
std::optional<FrameSites>
matchingFrame(const BinaryImage &Image, const ExceptionFunction &EH,
              const std::set<va_t> &Resumes, va_t Exit,
              const coff_loader::ARM64UnwindFrame &Frame) {
  using K = UnwindOperationKind;
  constexpr unsigned Step = sizeof(uint32_t);
  const va_t Start = EH.CodeRange.Begin;
  if (!Frame.FramePointerBytes || *Frame.FramePointerBytes > Frame.StackBytes ||
      !llvm::isUInt<12>(Frame.StackBytes) || (Frame.StackBytes & 15) ||
      *Frame.FramePointerBytes < 16 || (Start & 3) || Resumes.empty() ||
      *Resumes.begin() <= Start || *Resumes.rbegin() >= Exit || (Exit & 3) ||
      Exit >= EH.CodeRange.End || EH.CodeRange.End - Exit < Step)
    return std::nullopt;
  const uint32_t Size = Frame.StackBytes;
  const uint32_t Offset = Size - *Frame.FramePointerBytes;
  const auto &Ops = EH.UnwindOperations;
  size_t Count = 0;
  while (Count < Ops.size() && Ops[Count].Kind != K::End)
    ++Count;
  // An allocation, at least the save of X29/LR, and the assignment of X29.
  if (Count < 3 || Count == Ops.size() ||
      Count > (*Resumes.begin() - Start) / Step ||
      Count > (Exit - *Resumes.rbegin()) / Step ||
      !Image.isCodeRange(Start, Count * Step))
    return std::nullopt;
  const auto *P = Image.readVA(Start, Count * Step);
  const va_t RestoreStart = Exit - (Count - 1) * Step;
  if (!Image.isCodeRange(RestoreStart, Count * Step))
    return std::nullopt;
  const auto *R = Image.readVA(RestoreStart, Count * Step);
  if (!P || !R)
    return std::nullopt;
  const auto Word = llvm::support::endian::read32le;
  if ((Ops[0].Kind != K::AddFramePointer &&
       !(Ops[0].Kind == K::SetFramePointer && Offset == 0)) ||
      Ops[0].StackOffset != Offset ||
      Word(P + (Count - 1) * Step) != (0x910003fdU | (Offset << 10)) ||
      Word(R + (Count - 1) * Step) != 0xd65f03c0U)
    return std::nullopt;
  std::vector<bool> Saved(Size);
  uint32_t Registers = 0;
  for (size_t I = 1; I < Count; ++I) {
    const auto &Op = Ops[I];
    const bool First = I + 1 == Count;
    const uint32_t Save = Word(P + (Count - 1 - I) * Step);
    const uint32_t Restore = Word(R + (I - 1) * Step);
    if (Op.StackOffset > Size || (Op.StackOffset & 7))
      return std::nullopt;
    if (Op.Kind == K::AllocateStack) {
      if (!First || Op.StackOffset != Size ||
          Save != (0xd10003ffU | (Size << 10)) ||
          Restore != (0x910003ffU | (Size << 10)))
        return std::nullopt;
      continue;
    }
    const bool Pair = Op.Kind == K::SaveRegisterPair ||
                      Op.Kind == K::SaveRegisterPairPreIndexed;
    const bool Indexed = Op.Kind == K::SaveRegisterPreIndexed ||
                         Op.Kind == K::SaveRegisterPairPreIndexed;
    const uint32_t Reg = Op.Register;
    const uint32_t Slot = Indexed ? 0 : Op.StackOffset;
    const uint32_t Width = Pair ? 16 : 8;
    if ((!Pair && !Indexed && Op.Kind != K::SaveRegister) || First != Indexed ||
        (Indexed && Op.StackOffset != Size) || Slot + Width > Size ||
        Op.RegisterClass != UnwindRegisterClass::GeneralPurpose ||
        (I == 1 ? (!Pair || Reg != 29 || Slot != Offset)
                : (Reg < 19 || Reg + Pair > 28)) ||
        Op.RegisterMask != ((Pair ? 3U : 1U) << Reg) ||
        (Registers & Op.RegisterMask))
      return std::nullopt;
    Registers |= Op.RegisterMask;
    for (uint32_t J = Slot; J < Slot + Width; ++J) {
      if (Saved[J])
        return std::nullopt;
      Saved[J] = true;
    }
    if (Pair) {
      const uint32_t Args = ((Reg + 1) << 10) | Reg;
      const uint32_t Imm = Op.StackOffset / 8;
      if (!llvm::isUInt<6>(Imm) ||
          Save != ((Indexed ? 0xa98003e0U : 0xa90003e0U) | Args |
                   (((Indexed ? -Imm : Imm) & 0x7f) << 15)) ||
          Restore !=
              ((Indexed ? 0xa8c003e0U : 0xa94003e0U) | Args | (Imm << 15)))
        return std::nullopt;
    } else if (Indexed) {
      if (!llvm::isInt<9>(Size) ||
          Save != (0xf8000fe0U | ((-Size & 0x1ff) << 12) | Reg) ||
          Restore != (0xf84007e0U | (Size << 12) | Reg))
        return std::nullopt;
    } else {
      const uint32_t Args = ((Slot / 8) << 10) | Reg;
      if (Save != (0xf90003e0U | Args) || Restore != (0xf94003e0U | Args))
        return std::nullopt;
    }
  }
  for (va_t Resume : Resumes) {
    if ((Resume & 3) || !Image.isCodeRange(Resume, Step))
      return std::nullopt;
    const auto *Load = Image.readVA(Resume, Step);
    if (!Load || !localLoad(Word(Load), Offset, Size, Saved))
      return std::nullopt;
  }
  return FrameSites{Start + (Count - 1) * Step, RestoreStart, Exit};
}

bool isParentCatch(const BinaryImage &Image, const ExceptionFunction &EH,
                   const LowCxxContinuationEntryEvidence &Entry) {
  if ((Entry.ReturnAddr & 3) || Entry.ReturnSeq < 0 ||
      Entry.ReturnAddr < Entry.SourceEntry ||
      !Image.isCodeRange(Entry.ReturnAddr, 4))
    return false;
  const auto *Handler =
      coff_loader::arm64CatchRecord(Image, EH, Entry.SourceEntry);
  if (!Handler || Handler->CodeRange.End <= Entry.ReturnAddr ||
      Handler->CodeRange.End - Entry.ReturnAddr < 4)
    return false;
  const auto *Return = Image.readVA(Entry.ReturnAddr, 4);
  return Return && llvm::support::endian::read32le(Return) == 0xd65f03c0U;
}

} // namespace

std::optional<coff_loader::ARM64UnwindFrame>
sharedARM64CxxFrame(const LowFunc &Low, const BinaryImage &Image) {
  if (Image.Arch != Arch::AArch64 || !Image.isCOFF() || Image.IsRelocatable ||
      Low.Blocks.empty() || !Low.ExceptionMetadata ||
      Low.CxxContinuationEntries.empty())
    return std::nullopt;
  const auto &EH = *Low.ExceptionMetadata;
  if (!EH.Cxx || EH.Cxx->IsCatchFunclet || EH.CodeRange.Begin != Low.Entry ||
      EH.CodeRange.End <= Low.Entry ||
      !coff_loader::msvcSourceCxxPersonality(EH.Personality) ||
      coff_loader::msvcCxxPart(*EH.Cxx, Low.Entry).Role !=
          coff_loader::MsvcCxxRole::Parent ||
      !coff_loader::msvcCxxBridgeRefusal(Image.Arch, EH, &Image).empty() ||
      Image.functionHasBytePatch(Low.Entry) ||
      Image.hasBytePatchIn(Low.Entry, EH.CodeRange.End - Low.Entry))
    return std::nullopt;
  const auto Frame = coff_loader::decodeARM64UnwindFrame(EH);
  if (!Frame)
    return std::nullopt;
  size_t Remaining = limits::kMaxSEHEstablisherFrameWork;
  if (Low.Blocks.size() > Remaining)
    return std::nullopt;
  Remaining -= Low.Blocks.size();
  va_t Exit = InvalidVA;
  for (const auto &B : Low.Blocks)
    if (!B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN) {
      if (Exit != InvalidVA)
        return std::nullopt;
      Exit = B.Ops.back().Addr;
    }
  if (Exit == InvalidVA)
    return std::nullopt;
  const size_t MapWork = EH.Cxx->IPMap.size() + EH.Cxx->UnwindMap.size() +
                         EH.Cxx->TryBlocks.size();
  size_t HandlerWork = 0;
  for (const auto &Try : EH.Cxx->TryBlocks)
    HandlerWork += Try.Handlers.size();
  auto Account = [&](size_t Count) {
    if (Count > Remaining)
      return false;
    Remaining -= Count;
    return true;
  };
  std::set<va_t> Resumes, Found;
  std::set<std::pair<va_t, int>> Sources;
  for (const auto &Entry : Low.CxxContinuationEntries) {
    if (!Account(1 + MapWork + HandlerWork) ||
        !Sources.emplace(Entry.ReturnAddr, Entry.ReturnSeq).second ||
        !isParentCatch(Image, EH, Entry))
      return std::nullopt;
    Resumes.insert(Entry.Target);
  }
  const auto Sites = matchingFrame(Image, EH, Resumes, Exit, *Frame);
  if (!Sites)
    return std::nullopt;

  // The entry is the sole ordinary source of the fixed frame. All other
  // paths must preserve both coordinates until the common result load.
  // Calls preserve SP and X29 under the Windows ARM64 convention.
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  bool Stack = false, FP = false, Shared = false;
  bool RestoredSP = false, RestoredFP = false;
  if (Low.Blocks.front().StartAddr != Low.Entry ||
      Low.Blocks.size() > Remaining)
    return std::nullopt;
  for (const auto &Block : Low.Blocks) {
    if (!Account(1 + Block.Ops.size() + Block.Succs.size()) ||
        !Block.ExceptionalPreds.empty() || Block.StartAddr < Low.Entry ||
        Block.StartAddr >= Block.EndAddr || Block.EndAddr > EH.CodeRange.End)
      return std::nullopt;
    const bool Returns =
        !Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::RETURN;
    if (Returns &&
        (Block.StartAddr > Sites->Restore ||
         Block.EndAddr != Sites->Return + 4 ||
         Block.Ops.back().Addr != Sites->Return || !Block.Succs.empty()))
      return std::nullopt;
    if (!Returns && Block.StartAddr <= Sites->Return &&
        Block.EndAddr > Sites->Restore)
      return std::nullopt;
    const bool Resume = Resumes.count(Block.StartAddr);
    if (Resume) {
      if (!Found.insert(Block.StartAddr).second)
        return std::nullopt;
      // An IP-to-state interval may cover the load and its successors.
      // Only external funclet references supply no input to this join.
      for (const auto &Edge : Block.ExceptionalSuccs) {
        if (!Account(1 + MapWork + HandlerWork) || Edge.BlockId >= 0 ||
            Edge.SourceVA != InvalidVA || !Edge.TargetVA)
          return std::nullopt;
        const auto Role = coff_loader::msvcCxxPart(*EH.Cxx, Edge.TargetVA).Role;
        if (!(Edge.Kind == ExceptionalEdgeKind::CxxCatch &&
              Role == coff_loader::MsvcCxxRole::CatchBlock) &&
            !(Edge.Kind == ExceptionalEdgeKind::CxxCleanup &&
              Role == coff_loader::MsvcCxxRole::UnwindAction))
          return std::nullopt;
      }
      Shared |= !Block.Preds.empty();
    }
    const bool Entry = Block.StartAddr == Low.Entry;
    const bool Separate = Resume && Block.Preds.empty();
    if ((Entry || Separate) != Block.Preds.empty() ||
        (!Entry && !Resume &&
         (Low.OrdinaryModuleAnalysisRoots.count(Block.StartAddr) ||
          Low.ModuleAnalysisRoots.count(Block.StartAddr))))
      return std::nullopt;
    for (const auto &Op : Block.Ops) {
      // An indexed scalar memory access has no implicit writeback.
      // Its explicit result is subject to the same SP/X29 checks below.
      if ((Op.Opcode == NdOp::INTRINSIC &&
           !lowAArch64AddressMemoryShapeIsValid(Op)) ||
          Op.Opcode == NdOp::INDIR_BR)
        return std::nullopt;
      if (!Op.Output.isReg())
        continue;
      const auto Reg = Op.Output.Offset;
      if (Reg != TRI.StackPointer && Reg != TRI.FramePointer)
        continue;
      // Source projection has already initialized a disconnected entry
      // before SSA rechecks the whole group. Accept only those exact
      // definitions, in the order that still reads the incoming SP.
      if (Separate && Op.Seq < 0) {
        const bool SP = Reg == TRI.StackPointer;
        if (Block.Ops.size() < 2 || &Op != &Block.Ops[SP ? 1 : 0] ||
            Op.Seq != (SP ? -1 : -2) || Op.Addr != Block.StartAddr ||
            Op.Opcode != NdOp::INT_SUB || Op.Output.Size != TRI.PointerSize ||
            Op.NumInputs != 2 ||
            Op.Inputs[0] != NdVar::reg(TRI.StackPointer, TRI.PointerSize) ||
            Op.Inputs[1] != NdVar::scalar(SP ? Frame->StackBytes
                                             : *Frame->FramePointerBytes,
                                          TRI.PointerSize))
          return std::nullopt;
        continue;
      }
      // Only the physically matched LDP and final stack adjustment
      // may restore the saved coordinates. A loop backedge cannot
      // pass through either instruction before returning.
      if (Returns && Op.Output.Size == TRI.PointerSize &&
          Op.Addr ==
              (Reg == TRI.StackPointer ? Sites->Return - 4 : Sites->Restore)) {
        bool &Seen = Reg == TRI.StackPointer ? RestoredSP : RestoredFP;
        if (Seen)
          return std::nullopt;
        Seen = true;
        continue;
      }
      bool &Seen = Reg == TRI.StackPointer ? Stack : FP;
      const va_t At = Reg == TRI.StackPointer ? Low.Entry : Sites->SetFP;
      if (Seen || !Entry || Op.Addr != At || Op.Output.Size != TRI.PointerSize)
        return std::nullopt;
      Seen = true;
    }
  }
  if (!Shared || Found != Resumes || !Stack || !FP || !RestoredSP ||
      !RestoredFP)
    return std::nullopt;
  // A cycle can have a predecessor at every block and still be a separate
  // component. Start only at the prologue and proven disconnected resumes.
  std::vector<bool> Reached(Low.Blocks.size());
  llvm::SmallVector<int> Pending{0};
  Reached[0] = true;
  for (size_t I = 1; I < Low.Blocks.size(); ++I)
    if (Low.Blocks[I].Preds.empty() && Resumes.count(Low.Blocks[I].StartAddr)) {
      Reached[I] = true;
      Pending.push_back(I);
    }
  size_t Count = 0;
  while (!Pending.empty()) {
    const int Index = Pending.pop_back_val();
    const auto &Block = Low.Blocks[Index];
    if (Block.Id != Index)
      return std::nullopt;
    ++Count;
    for (int Next : Block.Succs) {
      if (Next < 0 || static_cast<size_t>(Next) >= Reached.size())
        return std::nullopt;
      if (!Reached[Next]) {
        Reached[Next] = true;
        Pending.push_back(Next);
      }
    }
  }
  if (Count != Low.Blocks.size())
    return std::nullopt;
  return Frame;
}

} // namespace neverd
