//===- SBFDataflowTransfer.cpp - Solana SBF transfer functions ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What one instruction does to the tracked machine state: the constant and
/// address arithmetic a register write performs, the bytes a store leaves in
/// scratch, and what a call or a syscall's declared write windows invalidate.
///
//===----------------------------------------------------------------------===//

#include "neverd/sbf/SBFConstants.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::sbf {
namespace {

uint64_t normalizeResult(const MedInstruction &Instruction, uint64_t Value) {
  if (Instruction.Width == kWordBitWidth)
    return extendALU32Result(static_cast<uint32_t>(Value),
                             Instruction.Semantics.Result);
  return Value;
}

uint64_t instructionImmediate(const MedInstruction &Instruction) {
  return normalizeImmediate(Instruction.Immediate,
                            Instruction.Semantics.Immediate);
}

void applyAddSubImmediate(const MedInstruction &Instruction,
                          RegisterValue &Value) {
  const uint64_t Immediate = instructionImmediate(Instruction);
  if (Value.ValueKind == RegisterValue::Kind::Constant) {
    Value.Value = normalizeResult(
        Instruction,
        *evaluateScalarALU(Instruction.Op, Instruction.Width, Value.Value,
                           Immediate, Instruction.Semantics.SwapOperands));
    return;
  }

  if (Value.ValueKind == RegisterValue::Kind::UnsignedRange &&
      Instruction.Width == kDoubleWordBitWidth &&
      !Instruction.Semantics.SwapOperands) {
    const auto Range = *unsignedValueRange(Value);
    const uint64_t Delta =
        Instruction.Op == Operation::Add ? Immediate : uint64_t{0} - Immediate;
    const bool Negative = std::bit_cast<int64_t>(Delta) < 0;
    if ((!Negative && Delta <= UINT64_MAX - Range.Upper) ||
        (Negative && uint64_t{0} - Delta <= Range.Lower))
      Value = unsignedRangeValue({Range.Lower + Delta, Range.Upper + Delta});
    else
      Value = {};
    return;
  }
  const bool IsAddress =
      Value.ValueKind == RegisterValue::Kind::SymbolicAddress ||
      Value.ValueKind == RegisterValue::Kind::StackAddress ||
      Value.ValueKind == RegisterValue::Kind::RodataAddress ||
      Value.ValueKind == RegisterValue::Kind::InstructionDataAddress;
  if (!IsAddress || Instruction.Width != kDoubleWordBitWidth ||
      Instruction.Semantics.SwapOperands) {
    Value = {};
    return;
  }

  const int64_t Delta = std::bit_cast<int64_t>(Immediate);
  int64_t NewOffset = 0;
  const bool Overflow = Instruction.Op == Operation::Add
                            ? llvm::AddOverflow(Value.Offset, Delta, NewOffset)
                            : llvm::SubOverflow(Value.Offset, Delta, NewOffset);
  if (Overflow)
    Value = {};
  else
    Value.Offset = NewOffset;
}

/// The value a store writes, which is a register for the two-register form and
/// the sign-extended immediate otherwise.
RegisterValue storedValue(const MedInstruction &Instruction,
                          const RegisterState &Registers) {
  if (Instruction.Form == OperandForm::StoreReg)
    return Registers[Instruction.Src];
  return {RegisterValue::Kind::Constant, instructionImmediate(Instruction), 0};
}

/// The little-endian bytes a store of \p Value at \p ByteWidth leaves behind,
/// when the value denotes a number this analysis knows. An address counts: its
/// bytes are the address itself, which is how a pointer written into a
/// descriptor becomes readable at the call that follows the descriptor.
std::optional<llvm::SmallVector<uint8_t, 8>>
storedBytes(const RegisterValue &Value, unsigned ByteWidth) {
  if (ByteWidth == 0 || ByteWidth > sizeof(uint64_t))
    return std::nullopt;
  const std::optional<va_t> Number = effectiveAddress(Value, 0);
  if (!Number)
    return std::nullopt;
  llvm::SmallVector<uint8_t, 8> Bytes(sizeof(uint64_t));
  llvm::support::endian::write64le(Bytes.data(), *Number);
  Bytes.resize(ByteWidth);
  return Bytes;
}

void applyStore(const MedInstruction &Instruction, MachineState &State,
                bool TrackValues,
                llvm::function_ref<bool(const StoredRegisterMemory &,
                                        const RegisterValue &, unsigned)>
                    CertifiedDisjoint) {
  const auto &Base = State.Registers[Instruction.Dst];
  const auto Address = memoryAddress(Base, Instruction.Offset);
  const RegisterValue Value = storedValue(Instruction, State.Registers);
  const unsigned ByteWidth = Instruction.Width / kBitsPerByte;
  if (!Address) {
    // A range can constrain invalidation, but it cannot name the value that
    // a later load dereferences. Unknown writes still invalidate everything.
    State.Scratch.Values.invalidate(
        offsetMemoryAccess(Base, Instruction.Offset), ByteWidth,
        CertifiedDisjoint);
    State.Scratch.Memory.clear();
    return;
  }
  State.Scratch.Values.invalidate(*Address, ByteWidth, CertifiedDisjoint);
  if (TrackValues && State.Scratch.Values.canModelRange(*Address, ByteWidth))
    State.Scratch.Values.writeValues(*Address, Value, ByteWidth,
                                     CertifiedDisjoint);
  if (Address->ValueKind == RegisterValue::Kind::SymbolicAddress) {
    State.Scratch.Memory.clear();
    return;
  }
  const va_t Number = Address->Value;
  if (!isScratchAddress(Number)) {
    if (TrackValues && Address->ValueKind == RegisterValue::Kind::StackAddress)
      State.Scratch.Memory.clear();
    return;
  }
  if (!isScratchRange(Number, ByteWidth)) {
    if (TrackValues && Address->ValueKind == RegisterValue::Kind::StackAddress)
      State.Scratch.Memory.clear();
    else
      State.Scratch.clear();
    return;
  }
  if (const auto Bytes = storedBytes(Value, ByteWidth))
    State.Scratch.Memory.write(Number, *Bytes);
  else
    State.Scratch.Memory.invalidate(Number, ByteWidth);
}

/// The bytes at \p Address that either the program's own scratch or the loaded
/// image proves, empty when any of them is unproven.
llvm::ArrayRef<uint8_t> readProven(const MachineState &State,
                                   const ProgramImage &Image, va_t Address,
                                   uint64_t Size) {
  if (Size == 0)
    return {};
  if (const llvm::ArrayRef<uint8_t> Scratch =
          State.Scratch.Memory.read(Address, Size);
      !Scratch.empty())
    return Scratch;
  llvm::Expected<llvm::ArrayRef<uint8_t>> Mapped =
      Image.slice(Address, Size, /*DataAccess=*/true);
  if (!Mapped) {
    llvm::consumeError(Mapped.takeError());
    return {};
  }
  return *Mapped;
}

std::optional<uint64_t> constantArgument(const MachineState &State,
                                         SyscallArgument Argument) {
  const RegisterValue &Value = State.Registers[argumentRegister(Argument)];
  if (Value.ValueKind != RegisterValue::Kind::Constant)
    return std::nullopt;
  return Value.Value;
}

/// Forget everything one declared window of a syscall can overwrite.
void applySyscallWindow(
    const SyscallMemoryInfo &Window, MachineState &State,
    llvm::function_ref<bool(const StoredRegisterMemory &, const RegisterValue &,
                            unsigned)>
        CertifiedDisjoint) {
  const auto &Base = State.Registers[argumentRegister(Window.Argument)];
  const auto Number = effectiveAddress(Base, 0);
  const auto InvalidateKnownRange = [&](uint64_t Bytes) {
    State.Scratch.Values.invalidate(Base, Bytes, CertifiedDisjoint);
    if (!Number) {
      State.Scratch.Memory.clear();
    } else if (isScratchAddress(*Number)) {
      if (!isScratchRange(*Number, Bytes))
        State.Scratch.clear();
      else
        State.Scratch.Memory.invalidate(*Number, Bytes);
    }
  };
  if (const auto Bytes = Window.fixedBytes()) {
    InvalidateKnownRange(*Bytes);
    return;
  }
  if (const auto Length = Window.lengthArgument())
    if (const auto Bytes = constantArgument(State, *Length)) {
      InvalidateKnownRange(*Bytes);
      return;
    }
  State.Scratch.Values.clear();
  if (!Number)
    State.Scratch.Memory.clear();
  else if (isScratchAddress(*Number))
    State.Scratch.Memory.invalidateFrom(*Number);
}

/// Record what the byte-moving syscalls leave behind.
///
/// They are the only syscalls whose result is bytes the caller chose, so they
/// are the only ones whose output this analysis can name. A program that
/// assembles an invocation payload gets it into place with one of these, and
/// without following them the payload at the invocation reads as unproven.
struct ModeledMemoryTransfer {
  RegisterValue Destination;
  uint64_t Size = 0;
  llvm::SmallVector<uint8_t> Bytes;
  StoredRegisterMemory Values;
};

/// Snapshot before invalidation: memmove permits overlapping ranges. Captured
/// addresses carry typed cells only; they never authorize an image/byte fold.
std::optional<ModeledMemoryTransfer>
modelMemoryTransfer(const MedInstruction &Instruction,
                    const MachineState &State, const ProgramImage &Image,
                    bool TrackValues) {
  const Syscall Which = Instruction.Syscall->ID;
  if (Which != Syscall::Memcpy && Which != Syscall::Memmove &&
      Which != Syscall::Memset)
    return std::nullopt;
  const auto Destination =
      memoryAddress(State.Registers[argumentRegister(SyscallArgument::Arg1)]);
  const auto Length = constantArgument(State, SyscallArgument::Arg3);
  if (!Destination || !Length || *Length == 0 ||
      *Length > kMaxModeledScratchBytes ||
      (TrackValues
           ? !State.Scratch.Values.canModelRange(*Destination, *Length)
           : (Destination->ValueKind != RegisterValue::Kind::SymbolicAddress &&
              !isScratchRange(Destination->Value, *Length))))
    return std::nullopt;
  ModeledMemoryTransfer Transfer{*Destination, *Length, {}, {}};
  Transfer.Values.setSymbolicAddresses(
      State.Scratch.Values.symbolicAddresses());
  if (Which == Syscall::Memset) {
    const auto Fill = constantArgument(State, SyscallArgument::Arg2);
    if (!Fill)
      return std::nullopt;
    if (Destination->ValueKind != RegisterValue::Kind::SymbolicAddress &&
        isScratchRange(Destination->Value, *Length))
      Transfer.Bytes.assign(*Length, static_cast<uint8_t>(*Fill));
    uint64_t Word = 0;
    for (unsigned Byte = 0; Byte < sizeof(Word); ++Byte)
      Word |= static_cast<uint64_t>(static_cast<uint8_t>(*Fill))
              << (Byte * kBitsPerByte);
    if (TrackValues)
      for (uint64_t Offset = 0; Offset + sizeof(Word) <= *Length;
           Offset += sizeof(Word))
        if (const auto Address = memoryAddress(*Destination, Offset))
          Transfer.Values.writeValues(
              *Address, RegisterValue{RegisterValue::Kind::Constant, Word, 0});
    return Transfer;
  }
  const auto Source =
      memoryAddress(State.Registers[argumentRegister(SyscallArgument::Arg2)]);
  if (!Source)
    return std::nullopt;
  llvm::ArrayRef<uint8_t> Bytes;
  if (Source->ValueKind != RegisterValue::Kind::SymbolicAddress) {
    if (Source->ValueKind == RegisterValue::Kind::StackAddress)
      Bytes = State.Scratch.Memory.read(Source->Value, *Length);
    else
      Bytes = readProven(State, Image, Source->Value, *Length);
  }
  if (Bytes.empty() &&
      (!TrackValues || !State.Scratch.Values.canModelRange(*Source, *Length)))
    return std::nullopt;
  if (Destination->ValueKind != RegisterValue::Kind::SymbolicAddress &&
      isScratchRange(Destination->Value, *Length))
    Transfer.Bytes.assign(Bytes.begin(), Bytes.end());
  if (TrackValues)
    Transfer.Values.copyFrom(State.Scratch.Values, *Source, *Destination,
                             *Length);
  if (TrackValues && Source->ValueKind == RegisterValue::Kind::Constant &&
      Image.findRegion(Source->Value, *Length, /*DataAccess=*/true))
    for (uint64_t Offset = 0; Offset + sizeof(uint64_t) <= *Length;
         Offset += sizeof(uint64_t))
      if (const auto Address = memoryAddress(*Destination, Offset))
        Transfer.Values.writeValues(
            *Address,
            RegisterValue{
                RegisterValue::Kind::Constant,
                llvm::support::endian::read64le(Bytes.data() + Offset), 0});
  return Transfer;
}

void applyCall(const MedInstruction &Instruction, MachineState &State,
               const ProgramImage &Image, bool TrackValues,
               llvm::function_ref<bool(const StoredRegisterMemory &,
                                       const RegisterValue &, unsigned)>
                   CertifiedDisjoint) {
  if (Instruction.Call != CallKind::Syscall || !Instruction.Syscall) {
    // Anything other than a resolved syscall is a function this analysis has
    // no proven mod/ref summary for. SBF heap addresses are process-global and
    // stack addresses can be reconstructed, so argument registers alone can
    // never prove that the callee cannot reach a tracked byte.
    State.Scratch.clear();
    return;
  }

  const std::optional<ModeledMemoryTransfer> Transfer =
      modelMemoryTransfer(Instruction, State, Image, TrackValues);
  // A syscall with no write window is exactly one that preservesCallerMemory
  // reports as harmless, and this loop leaves the model untouched for it.
  for (const SyscallMemoryInfo &Window :
       getSyscallMemory(Instruction.Syscall->ID))
    if (Window.Access == SyscallMemoryAccess::Write)
      applySyscallWindow(Window, State, CertifiedDisjoint);
  if (Transfer) {
    if (!Transfer->Bytes.empty())
      State.Scratch.Memory.write(Transfer->Destination.Value, Transfer->Bytes);
    State.Scratch.Values.copyFrom(Transfer->Values, Transfer->Destination,
                                  Transfer->Destination, Transfer->Size,
                                  CertifiedDisjoint);
  }
}

size_t medInstructionSlotCount(const MedIR &IR) {
  size_t Slots = 0;
  for (const MedInstruction &Instruction : IR.Instructions)
    Slots = std::max(Slots, Instruction.Slot + 1);
  return Slots;
}

} // namespace

//===----------------------------------------------------------------------===//
// Transfer
//===----------------------------------------------------------------------===//
RegisterValue offsetMemoryAccess(RegisterValue Base, int64_t Displacement) {
  if (Base.ValueKind == RegisterValue::Kind::UnsignedRange) {
    const auto Range = *addressValueRange(Base);
    const auto Delta = static_cast<uint64_t>(Displacement);
    return unsignedRangeValue({Range.Lower + Delta, Range.Upper + Delta});
  }
  MedInstruction Add;
  Add.Op = Operation::Add;
  Add.Width = kDoubleWordBitWidth;
  Add.Immediate = static_cast<uint64_t>(Displacement);
  Add.Semantics.Immediate = ImmediateExtension::Full64;
  applyAddSubImmediate(Add, Base);
  return Base;
}

MedInstructionIndex::MedInstructionIndex(const MedIR &IR)
    : MedInstructionIndex(IR, medInstructionSlotCount(IR)) {}

MedInstructionIndex::MedInstructionIndex(const MedIR &IR, size_t SlotCount)
    : BySlot(SlotCount) {
  for (const MedInstruction &Instruction : IR.Instructions)
    if (Instruction.Slot < SlotCount)
      BySlot[Instruction.Slot] = &Instruction;
}

const MedInstruction *MedInstructionIndex::find(size_t Slot) const {
  return Slot < BySlot.size() ? BySlot[Slot] : nullptr;
}

const MedInstruction *
MedInstructionIndex::lastInBlock(const BasicBlock &Block) const {
  size_t End = std::min(Block.EndSlot, BySlot.size());
  while (End > Block.StartSlot)
    if (const MedInstruction *Instruction = BySlot[--End])
      return Instruction;
  return nullptr;
}

bool consumesScratchFacts(const MedInstruction &Instruction) {
  if (!Instruction.Syscall ||
      !dispatchesRuntimeSyscall(Instruction.Call, Instruction.Dispatch))
    return false;
  return hasEffect(Instruction.Syscall->Effects, SyscallEffect::CPI) ||
         Instruction.Syscall->Category == SyscallCategory::PDA;
}

void applyRegisterTransfer(const MedInstruction &Instruction,
                           RegisterState &State, const ProgramImage &Image,
                           const StoredRegisterMemory *Scratch,
                           bool PairwiseRanges) {
  auto SetConstant = [&](uint64_t Value) {
    State[Instruction.Dst] = {RegisterValue::Kind::Constant, Value, 0};
  };

  if (Instruction.Op == Operation::Load) {
    // Read the base before killing Dst: a load may overwrite its own address
    // register. ProgramImage contains only immutable, relocated image bytes;
    // neither caller scratch nor account/input memory can authorize a fold.
    const RegisterValue Base = State[Instruction.Src];
    const auto Address = effectiveAddress(Base, Instruction.Offset);
    State[Instruction.Dst] = {};
    const unsigned Width = Instruction.Semantics.MemoryWidth;
    if (Scratch)
      if (const auto Key = memoryAddress(Base, Instruction.Offset))
        State[Instruction.Dst] =
            Scratch->loadValues(*Key, Width / kBitsPerByte).singleton();
    if (Address && Base.ValueKind != RegisterValue::Kind::StackAddress &&
        (Width == kBitsPerByte || Width == kHalfWordBitWidth ||
         Width == kWordBitWidth || Width == kDoubleWordBitWidth)) {
      const unsigned ByteWidth = Width / kBitsPerByte;
      if (const ProgramRegion *Region =
              Image.findRegion(*Address, ByteWidth, /*DataAccess=*/true)) {
        const size_t Offset = static_cast<size_t>(*Address - Region->Address);
        uint64_t Value = 0;
        for (unsigned Byte = 0; Byte < ByteWidth; ++Byte)
          Value |= static_cast<uint64_t>(Region->Bytes[Offset + Byte])
                   << (Byte * kBitsPerByte);
        SetConstant(Value);
      }
    }
  } else if (Instruction.Op == Operation::LoadImm) {
    SetConstant(
        normalizeResult(Instruction, instructionImmediate(Instruction)));
  } else if (Instruction.Op == Operation::Mov) {
    if (Instruction.Form == OperandForm::DstImm) {
      SetConstant(
          normalizeResult(Instruction, instructionImmediate(Instruction)));
    } else {
      const RegisterValue Source = State[Instruction.Src];
      if (Source.ValueKind == RegisterValue::Kind::Constant)
        SetConstant(normalizeResult(Instruction, Source.Value));
      else if (Instruction.Width == kDoubleWordBitWidth)
        State[Instruction.Dst] = Source;
      else
        State[Instruction.Dst] = {};
    }
  } else if ((Instruction.Op == Operation::Add ||
              Instruction.Op == Operation::Sub) &&
             Instruction.Form == OperandForm::DstImm) {
    applyAddSubImmediate(Instruction, State[Instruction.Dst]);
  } else if ((Instruction.Op == Operation::Add ||
              Instruction.Op == Operation::Sub) &&
             Instruction.Form == OperandForm::DstSrc &&
             (State[Instruction.Src].ValueKind ==
                  RegisterValue::Kind::Constant ||
              (Instruction.Op == Operation::Add &&
               Instruction.Width == kDoubleWordBitWidth &&
               State[Instruction.Dst].ValueKind ==
                   RegisterValue::Kind::Constant &&
               State[Instruction.Src].ValueKind ==
                   RegisterValue::Kind::UnsignedRange))) {
    const bool Commute =
        State[Instruction.Src].ValueKind != RegisterValue::Kind::Constant;
    MedInstruction Immediate = Instruction;
    Immediate.Form = OperandForm::DstImm;
    Immediate.Semantics.Source = OperandSourceKind::Immediate;
    Immediate.Semantics.Immediate = ImmediateExtension::Full64;
    Immediate.Immediate =
        State[Commute ? Instruction.Dst : Instruction.Src].Value;
    if (Commute)
      State[Instruction.Dst] = State[Instruction.Src];
    applyAddSubImmediate(Immediate, State[Instruction.Dst]);
  } else if ((Instruction.Op == Operation::Add ||
              Instruction.Op == Operation::Sub) &&
             PairwiseRanges && Instruction.Form == OperandForm::DstSrc &&
             Instruction.Width == kDoubleWordBitWidth &&
             !Instruction.Semantics.SwapOperands &&
             State[Instruction.Src].ValueKind ==
                 RegisterValue::Kind::UnsignedRange &&
             (State[Instruction.Dst].ValueKind ==
                  RegisterValue::Kind::Constant ||
              State[Instruction.Dst].ValueKind ==
                  RegisterValue::Kind::UnsignedRange)) {
    const auto Left = *unsignedValueRange(State[Instruction.Dst]);
    const auto Right = *unsignedValueRange(State[Instruction.Src]);
    State[Instruction.Dst] = {};
    if (Left.Lower <= Left.Upper && Right.Lower <= Right.Upper) {
      if (Instruction.Op == Operation::Add &&
          Right.Upper <= UINT64_MAX - Left.Upper)
        State[Instruction.Dst] = unsignedRangeValue(
            {Left.Lower + Right.Lower, Left.Upper + Right.Upper});
      else if (Instruction.Op == Operation::Sub && Left.Lower >= Right.Upper)
        State[Instruction.Dst] = unsignedRangeValue(
            {Left.Lower - Right.Upper, Left.Upper - Right.Lower});
    }
  } else if (Instruction.Op == Operation::HighOr &&
             State[Instruction.Dst].ValueKind ==
                 RegisterValue::Kind::Constant) {
    State[Instruction.Dst].Value |=
        static_cast<uint64_t>(static_cast<uint32_t>(Instruction.Immediate))
        << kWordBitWidth;
  } else if (Instruction.Semantics.WritesDestination) {
    const auto Left = State[Instruction.Dst];
    const auto Right =
        Instruction.Semantics.Source == OperandSourceKind::SourceRegister
            ? State[Instruction.Src]
            : RegisterValue{RegisterValue::Kind::Constant,
                            instructionImmediate(Instruction), 0};
    // A full-width identity mask preserves the exact value, including an
    // affine address. Truncated masks still use the numeric/conservative
    // transfer below; their result need not identify the original pointer.
    if (Instruction.Op == Operation::And &&
        Instruction.Width == kDoubleWordBitWidth &&
        Right.ValueKind == RegisterValue::Kind::Constant &&
        Right.Value == UINT64_MAX)
      return;
    if (Instruction.Op == Operation::And &&
        Instruction.Width == kDoubleWordBitWidth &&
        Right.ValueKind == RegisterValue::Kind::Constant &&
        (Right.Value == 0 || std::has_single_bit(~Right.Value + 1))) {
      const auto Bounds =
          Scratch ? Scratch->valueRange(Left) : unsignedValueRange(Left);
      if (Bounds && Bounds->Lower <= Bounds->Upper) {
        // Clearing a low-bit suffix is monotone on a nonwrapping unsigned
        // enclosure, including a capture's path-local bound. Project its
        // numeric bounds, never its private ID or its pointer identity.
        State[Instruction.Dst] = unsignedRangeValue(
            {*evaluateScalarALU(Operation::And, Instruction.Width,
                                Bounds->Lower, Right.Value),
             *evaluateScalarALU(Operation::And, Instruction.Width,
                                Bounds->Upper, Right.Value)});
        return;
      }
    }
    // Symbolic addresses are affine expressions, never numeric ALU operands.
    const auto Value =
        Left.ValueKind == RegisterValue::Kind::Constant &&
                (Instruction.Op == Operation::Neg ||
                 Right.ValueKind == RegisterValue::Kind::Constant)
            ? evaluateScalarALU(Instruction.Op, Instruction.Width, Left.Value,
                                Right.Value, Instruction.Semantics.SwapOperands)
            : std::nullopt;
    State[Instruction.Dst] = {};
    if (Value) {
      SetConstant(normalizeResult(Instruction, *Value));
    } else if (Instruction.Width == kDoubleWordBitWidth &&
               Right.ValueKind == RegisterValue::Kind::Constant) {
      if (Instruction.Op == Operation::And) {
        // Every masked scalar lies between zero and the mask, even when
        // the input is unknown or the mask has holes. This numeric enclosure
        // carries no affine address or captured-object identity.
        State[Instruction.Dst] = unsignedRangeValue({0, Right.Value});
      } else if (Instruction.Op == Operation::LSh &&
                 Left.ValueKind == RegisterValue::Kind::UnsignedRange) {
        const auto Bounds = *unsignedValueRange(Left);
        // Use the scalar owner for the effective shift count. Multiplication
        // by its power of two is monotone only while no input can wrap.
        const uint64_t Scale = *evaluateScalarALU(
            Operation::LSh, Instruction.Width, 1, Right.Value);
        if (Bounds.Lower <= Bounds.Upper && Bounds.Upper <= UINT64_MAX / Scale)
          State[Instruction.Dst] =
              unsignedRangeValue({Bounds.Lower * Scale, Bounds.Upper * Scale});
      } else if (Instruction.Op == Operation::Mul &&
                 Left.ValueKind == RegisterValue::Kind::UnsignedRange) {
        const auto Bounds = *unsignedValueRange(Left);
        if (Right.Value == 0)
          SetConstant(0);
        else if (Bounds.Lower <= Bounds.Upper &&
                 Bounds.Upper <= UINT64_MAX / Right.Value)
          State[Instruction.Dst] = unsignedRangeValue(
              {Bounds.Lower * Right.Value, Bounds.Upper * Right.Value});
      }
    }
  }

  if (Instruction.Call != CallKind::None)
    for (unsigned Register = 0;
         Register < callClobberedRegisterCount(Instruction.Call); ++Register)
      State[Register] = {};
}

void applyTransfer(const MedInstruction &Instruction, MachineState &State,
                   const ProgramImage &Image, ScratchLoadPolicy Loads,
                   llvm::function_ref<bool(const StoredRegisterMemory &,
                                           const RegisterValue &, unsigned)>
                       CertifiedDisjoint) {
  if (Instruction.Op == Operation::Store)
    applyStore(Instruction, State, Loads == ScratchLoadPolicy::ProvenValues,
               CertifiedDisjoint);
  if (Instruction.Call != CallKind::None)
    applyCall(Instruction, State, Image,
              Loads == ScratchLoadPolicy::ProvenValues, CertifiedDisjoint);
  applyRegisterTransfer(Instruction, State.Registers, Image,
                        Loads == ScratchLoadPolicy::ProvenValues
                            ? &State.Scratch.Values
                            : nullptr);
}

} // namespace neverd::sbf
