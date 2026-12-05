//===- MachineOutlinedRoutine.cpp - Code a compiler outlined --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lifts the straight-line body of a routine LLVM's machine outliner
/// synthesized, for the calls that run it in their place.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/MachineOutlinedRoutine.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

namespace neverd {

namespace {

#define NEVERD_SIGS_SYNTAX_CHAR(Name, Value)                                   \
  [[maybe_unused]] constexpr char Name = Value;
#include "neverd/sigs/LinkerSyntax.def"

constexpr llvm::StringLiteral MachineOutlinedPrefixes[] = {
#define NEVERD_SIGS_SYNTHESIZED_ROUTINE_PREFIX(Value) Value,
#include "neverd/sigs/LinkerSyntax.def"
};

/// Whether \p Value names any byte of the register at \p Offset.
bool overlapsRegister(const NdVar &Value, uint64_t Offset, uint16_t Width) {
  return Value.isReg() && Value.Size && Value.Offset < Offset + Width &&
         Offset < Value.Offset + Value.Size;
}

} // namespace

bool isMachineOutlinedRoutineName(llvm::StringRef Name) {
  Name.consume_front(llvm::StringRef(&ReservedNamePrefix, 1));
  return llvm::any_of(MachineOutlinedPrefixes, [&](llvm::StringRef Prefix) {
    llvm::StringRef Number = Name;
    return Number.consume_front(Prefix) && !Number.empty() &&
           llvm::isDigit(Number.front()) && llvm::isDigit(Number.back()) &&
           llvm::all_of(Number, [](char C) {
             return llvm::isDigit(C) || C == SynthesizedNumberSeparator;
           });
  });
}

std::vector<std::pair<va_t, uint64_t>>
machineOutlinedRoutineEntries(const BinaryImage &Img) {
  std::vector<std::pair<va_t, uint64_t>> Entries;
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc && Sym.Origin == NameOrigin::Stated &&
        isMachineOutlinedRoutineName(Sym.Name))
      Entries.emplace_back(normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode),
                           Sym.Size);
  llvm::sort(Entries);
  return Entries;
}

std::optional<MachineOutlinedBody>
machineOutlinedRoutineBody(const BinaryImage &Img, va_t Entry, uint64_t Size,
                           llvm::function_ref<bool(va_t)> StartsFunction) {
  if (Img.Arch != Arch::AArch64)
    return std::nullopt;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  // A decoder of its own: the caller's still holds the call it decoded.
  Decoder Dec;
  if (!Dec.init(Img))
    return std::nullopt;
  MachineOutlinedBody Body;
  va_t At = Entry;
  for (unsigned Count = 0;
       Count < limits::ir::kMachineOutlinedRoutineInstructionLimit; ++Count) {
    if ((At != Entry && StartsFunction(At)) || (Size && At - Entry >= Size))
      return std::nullopt;
    const auto *Seg = Img.getSegmentFor(At);
    if (!Seg || At < Seg->VA || At - Seg->VA >= Seg->Data.size() ||
        !Dec.selectMode(Img, At))
      return std::nullopt;
    const size_t Offset = static_cast<size_t>(At - Seg->VA);
    DecodedExecutionUnit Unit;
    const int Bytes = Dec.decodeUnitForLift(
        Seg->Data.data() + Offset, Seg->Data.size() - Offset, At, Unit);
    if (Bytes <= 0 || Unit.HasDelaySlot)
      return std::nullopt;
    std::vector<LowOp> Ops;
    try {
      Dec.liftUnitToLow(Unit, Ops);
    } catch (const UnliftedInstruction &) {
      return std::nullopt;
    }
    const LowOp *Transfer = nullptr;
    for (const LowOp &Op : Ops) {
      // A write of X30 would send the return or the moved call elsewhere; a
      // read sees the address the call left there.  The caller's stack
      // pointer is the routine's only while it stays put.
      if (overlapsRegister(Op.Output, TRI.LinkRegister, TRI.PointerSize) ||
          overlapsRegister(Op.Output, TRI.StackPointer, TRI.PointerSize))
        return std::nullopt;
      switch (Op.Opcode) {
      case NdOp::BRANCH:
      case NdOp::COND_BR:
      case NdOp::INDIR_BR:
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::RETURN:
        if (Transfer)
          return std::nullopt;
        Transfer = &Op;
        break;
      default:
        break;
      }
    }
    const va_t Next = At + static_cast<va_t>(Bytes);
    if (!Transfer) {
      // A trap lifts to an intrinsic, yet nothing runs after it.
      if (Dec.isFunctionTerminator(Unit.Head))
        return std::nullopt;
      Body.Ops.insert(Body.Ops.end(), Ops.begin(), Ops.end());
      At = Next;
      continue;
    }
    if (Size && Next - Entry != Size)
      return std::nullopt;
    switch (Transfer->Opcode) {
    case NdOp::RETURN:
      if (Transfer->NumInputs != 1 ||
          !overlapsRegister(Transfer->Inputs[0], TRI.LinkRegister,
                            TRI.PointerSize))
        return std::nullopt;
      Body.Exit = MachineOutlinedBody::ExitKind::Return;
      break;
    case NdOp::BRANCH:
      // The jump to what the outliner moved in: no part of this routine.
      if (Transfer->NumInputs != 1 || !Transfer->Inputs[0].isConst() ||
          (Transfer->Inputs[0].Offset >= Entry &&
           Transfer->Inputs[0].Offset < Next))
        return std::nullopt;
      Body.Exit = MachineOutlinedBody::ExitKind::Call;
      Body.CallTarget = Transfer->Inputs[0].Offset;
      break;
    case NdOp::INDIR_BR:
      if (Transfer->NumInputs != 1 || !Transfer->Inputs[0].isReg())
        return std::nullopt;
      Body.Exit = MachineOutlinedBody::ExitKind::IndirectCall;
      Body.CallThrough = Transfer->Inputs[0];
      break;
    default:
      return std::nullopt;
    }
    for (const LowOp &Op : Ops)
      if (&Op != Transfer)
        Body.Ops.push_back(Op);
    return Body;
  }
  return std::nullopt;
}

} // namespace neverd
