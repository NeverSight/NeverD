//===- X64UnwindFrame.cpp - Windows x64 fixed frames --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/X64UnwindFrame.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Errc.h"

#include <limits>

namespace neverd {

static llvm::Expected<X64UnwindFrame>
decodeFixedFrame(const ExceptionFunction &EH,
                 llvm::ArrayRef<UnwindOperation> Operations,
                 bool AllowFrameRegister, size_t *WorkRemaining) {
  const auto Fail = [](const char *Why) {
    return llvm::createStringError(llvm::errc::not_supported, Why);
  };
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
      (!HasFrameRegister && EH.FrameOffset))
    return Fail("unsupported unwind or frame-register contract");

  X64UnwindFrame Frame;
  struct Allocation {
    bool Push = false;
    uint64_t Bytes = 0;
  };
  // In the codes' order: from the prologue's last instruction back to its
  // first.
  std::vector<Allocation> Allocations;
  std::vector<std::pair<uint64_t, uint64_t>> Saves;
  // X64 CodeOffset is the byte offset of the prologue instruction end.
  uint32_t PreviousOffset = EH.PrologueSize;
  bool SawSetFramePointer = false;
  for (const UnwindOperation &Op : Operations) {
    if (WorkRemaining) {
      if (!*WorkRemaining)
        return Fail("work budget exhausted");
      --*WorkRemaining;
    }
    if (UnwindV2 && Op.Kind == UnwindOperationKind::Epilog)
      continue;
    if (!Op.CodeOffset || Op.CodeOffset > PreviousOffset)
      return Fail("invalid unwind instruction offset");
    PreviousOffset = Op.CodeOffset;
    uint64_t Bytes = 0;
    bool Push = false;
    switch (Op.Kind) {
    case UnwindOperationKind::PushNonVolatile:
      Bytes = 8;
      Push = true;
      break;
    case UnwindOperationKind::AllocateSmall:
    case UnwindOperationKind::AllocateLarge:
      Bytes = Op.StackOffset;
      if (!Bytes || Bytes % 8)
        return Fail("invalid fixed allocation");
      break;
    case UnwindOperationKind::SaveNonVolatile:
    case UnwindOperationKind::SaveNonVolatileFar:
      Saves.push_back({Op.StackOffset, 8});
      break;
    case UnwindOperationKind::SaveXMM128:
    case UnwindOperationKind::SaveXMM128Far:
      Saves.push_back({Op.StackOffset, 16});
      break;
    case UnwindOperationKind::SetFramePointer:
      if (!HasFrameRegister || SawSetFramePointer)
        return Fail("frame register disagrees with UWOP_SET_FPREG");
      SawSetFramePointer = true;
      Frame.FrameRegister = EH.FrameRegister;
      Frame.SetFramePointerOffset = Op.CodeOffset;
      break;
    default:
      return Fail("unwind action has no certified fixed SP effect");
    }
    if (Bytes && (!Frame.Adjustments.emplace(Op.CodeOffset, Bytes).second ||
                  Bytes > uint64_t(std::numeric_limits<int64_t>::max()) -
                              Frame.EstablisherBytes ||
                  Bytes > uint64_t(std::numeric_limits<int64_t>::max()) -
                              Frame.AllocatedBytes))
      return Fail("conflicting or overflowing allocation");
    // Below the frame register the establisher does not move.
    if (!HasFrameRegister || SawSetFramePointer)
      Frame.EstablisherBytes += Bytes;
    Frame.AllocatedBytes += Bytes;
    if (Bytes)
      Allocations.push_back({Push, Bytes});
  }
  if (HasFrameRegister && !SawSetFramePointer)
    return Fail("frame register disagrees with UWOP_SET_FPREG");

  // A pushed register sits just below what the prologue allocated before it.
  uint64_t Below = 0;
  for (auto It = Allocations.rbegin(); It != Allocations.rend(); ++It) {
    if (It->Push)
      Frame.SavedRegisterSlots.push_back(
          {-static_cast<int64_t>(Below + 8), -static_cast<int64_t>(Below)});
    Below += It->Bytes;
  }
  // RtlVirtualUnwind reads a saved register at its offset from the
  // EstablisherFrame.
  for (const auto &[Offset, Bytes] : Saves) {
    if (Offset > uint64_t(std::numeric_limits<int32_t>::max()))
      return Fail("saved register lies outside any frame");
    const int64_t Begin = static_cast<int64_t>(Offset) -
                          static_cast<int64_t>(Frame.EstablisherBytes);
    Frame.SavedRegisterSlots.push_back(
        {Begin, Begin + static_cast<int64_t>(Bytes)});
  }
  return Frame;
}

llvm::Expected<X64UnwindFrame> decodeX64UnwindFrame(const ExceptionFunction &EH,
                                                    bool AllowFrameRegister,
                                                    size_t *WorkRemaining) {
  return decodeFixedFrame(EH, EH.UnwindOperations, AllowFrameRegister,
                          WorkRemaining);
}

std::optional<X64UnwindMachineFrame>
x64UnwindMachineFrameAt(const ExceptionFunction &EH, va_t PC) {
  if (!EH.CodeRange.contains(PC) || EH.UnwindOperations.empty())
    return std::nullopt;
  const uint64_t Offset = PC - EH.CodeRange.Begin;
  if (Offset < EH.PrologueSize ||
      llvm::any_of(
          EH.Epilogs,
          [&](const UnwindEpilog &E) {
            return E.StartOffset >= 0 && Offset >= uint64_t(E.StartOffset) &&
                   Offset - uint64_t(E.StartOffset) <= E.LastInstructionOffset;
          }))
    return std::nullopt;
  // The machine frame precedes the fixed prologue in execution order.
  auto Ops = llvm::ArrayRef(EH.UnwindOperations);
  const auto &Machine = Ops.back();
  if (Machine.Kind != UnwindOperationKind::PushMachineFrame ||
      Machine.CodeOffset || Machine.OpInfo > 1)
    return std::nullopt;
  auto Fixed = decodeFixedFrame(EH, Ops.drop_back(), true, nullptr);
  if (!Fixed) {
    llvm::consumeError(Fixed.takeError());
    return std::nullopt;
  }
  X64UnwindMachineFrame Result{bool(Machine.OpInfo), std::nullopt};
  // V2 declares its epilogues. A V1 PC alone cannot exclude a restored FP.
  // The Win64 nonvolatile GPRs that may anchor a frame independently of RSP.
  const auto Reg = EH.FrameRegister;
  const bool StableGPR =
      Reg == 3 || (Reg >= 5 && Reg <= 7) || (Reg >= 12 && Reg <= 15);
  if (Fixed->FrameRegister && StableGPR && EH.UnwindVersion == 2) {
    const auto Delta = int64_t(Fixed->EstablisherBytes) - EH.FrameOffset;
    const int64_t SkipErrorCode = Result.HasErrorCode ? sizeof(uint64_t) : 0;
    if (Delta <= std::numeric_limits<int64_t>::max() - SkipErrorCode)
      Result.FrameRegisterDisplacement = Delta + SkipErrorCode;
  }
  return Result;
}

std::optional<X64EntryMachineFrame>
x64EntryMachineFrame(const ExceptionFunction &EH) {
  if ((EH.Encoding != ExceptionEncoding::X64UnwindV1 &&
       EH.Encoding != ExceptionEncoding::X64UnwindV2) ||
      EH.UnwindOperations.empty())
    return std::nullopt;
  // The codes run from the prologue's last instruction back to its first, so
  // the frame, which the prologue builds on, comes last.
  const auto Ops = llvm::ArrayRef(EH.UnwindOperations);
  const UnwindOperation &Machine = Ops.back();
  if (Machine.Kind != UnwindOperationKind::PushMachineFrame ||
      Machine.OpInfo > 1)
    return std::nullopt;
  X64EntryMachineFrame Frame;
  Frame.HasErrorCode = Machine.OpInfo == 1;
  Frame.DeclaredAt = Machine.CodeOffset;
  uint64_t Stub = 0;
  for (const UnwindOperation &Op : Ops.drop_back()) {
    if (Op.Kind == UnwindOperationKind::Epilog ||
        Op.Kind == UnwindOperationKind::Spare ||
        Op.CodeOffset > Machine.CodeOffset)
      continue;
    // An instruction of the prologue declares one operation. Before the
    // first, the codes describe what a stub did.
    if (Machine.CodeOffset || Op.CodeOffset)
      return std::nullopt;
    switch (Op.Kind) {
    case UnwindOperationKind::PushNonVolatile:
      Stub += sizeof(uint64_t);
      break;
    case UnwindOperationKind::AllocateSmall:
    case UnwindOperationKind::AllocateLarge:
      if (Op.StackOffset > std::numeric_limits<int32_t>::max())
        return std::nullopt;
      Stub += Op.StackOffset;
      break;
    case UnwindOperationKind::SetFramePointer:
    case UnwindOperationKind::SaveNonVolatile:
    case UnwindOperationKind::SaveNonVolatileFar:
    case UnwindOperationKind::SaveXMM128:
    case UnwindOperationKind::SaveXMM128Far:
      break;
    default:
      return std::nullopt;
    }
    if (Stub > std::numeric_limits<int32_t>::max())
      return std::nullopt;
  }
  Frame.StubBytes = static_cast<uint32_t>(Stub);
  Frame.Bytes = Frame.StubBytes + kX64MachineFrameBytes +
                (Frame.HasErrorCode ? kX64ErrorCodeBytes : 0);
  return Frame;
}

bool x64EntersBelowAnErrorCode(const ExceptionFunction &EH) {
  // Where a stub built what the codes describe before it jumped to the
  // function, or the codes lay a saved context out, neither says where the
  // stack pointer stood when the processor was done.
  const auto Frame = x64EntryMachineFrame(EH);
  return Frame && Frame->HasErrorCode && !Frame->DeclaredAt &&
         llvm::none_of(llvm::ArrayRef(EH.UnwindOperations).drop_back(),
                       [](const UnwindOperation &Op) {
                         return !Op.CodeOffset &&
                                Op.Kind != UnwindOperationKind::Epilog &&
                                Op.Kind != UnwindOperationKind::Spare;
                       });
}

} // namespace neverd
