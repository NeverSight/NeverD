//===- NdOpEmulator.cpp - Light-weight NdOp emulation -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements NdOpEmulator for computing switch-table targets by
/// executing NdOp sequences along data-flow paths.  This file holds the
/// machine state (registers, write-back memory, load log, call-preserved
/// register set) and the step/run driver; the per-opcode execution handlers
/// live in NdOpEmulatorExec.cpp.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/NdOpEmulator.h"

#include "SPU/Arithmetic.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/X86/X87Constant.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/ir/X86/X87GuardedValue.h"
#include "neverd/ir/X86/X87Stack.h"
#include "neverd/ir/intrinsics/AArch64/AArch64AddressMemory.h"
#include "neverd/ir/intrinsics/AArch64/AArch64CPA.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WritebackMemory.h"
#include "neverd/ir/intrinsics/IntegerMemory.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/M68K/TestAndSet.h"
#include "neverd/ir/intrinsics/PowerPC/PowerPCFixedPoint.h"
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.h"
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/intrinsics/X86/X86CompressExpand.h"
#include "neverd/ir/intrinsics/X86/X86RegisterShuffle.h"
#include "neverd/ir/low/AArch64WritebackMemory.h"
#include "neverd/ir/low/LowArchitecturalValue.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/LowRawEnvironment.h"
#include "neverd/ir/low/M68K/FieldByte.h"
#include "neverd/ir/low/M68K/IntegerTrap.h"
#include "neverd/ir/low/MIPS/MIPSControlTarget.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstring>
#include <map>
#include <span>
#include <utility>

namespace neverd {

namespace {

std::optional<uint64_t>
scalarCPAResult(const AArch64CPAOperation &Operation, uint64_t First,
                uint64_t Second, uint64_t Accumulator,
                std::optional<AArch64ScalarCPAControl> Checks) {
  uint64_t Base = First, Offset = Second;
  bool Overflow = false;
  if (Operation.Sources == 3) {
    int64_t Product;
    Overflow = llvm::MulOverflow(std::bit_cast<int64_t>(First),
                                 std::bit_cast<int64_t>(Second), Product);
    Offset = static_cast<uint64_t>(Product);
    Base = Accumulator;
  }
  const bool Subtract = Operation.Id == Intrinsic::A64_Subpt ||
                        Operation.Id == Intrinsic::A64_Msubpt;
  const uint64_t Result = Subtract ? Base - Offset : Base + Offset;
  if (Checks == AArch64ScalarCPAControl::Unchecked)
    return Result;
  const uint64_t Checked = aarch64CheckedPointerResult(
      Base, Result, Overflow && Checks != AArch64ScalarCPAControl::Addition);
  // Addition and product detection both select the same poisoned result.
  // If the extremes agree, the addition-only setting must agree as well.
  if (!Checks && Checked != Result)
    return std::nullopt;
  return Checked;
}

bool isInstructionControl(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::BRANCH:
  case NdOp::INDIR_BR:
  case NdOp::CALL:
  case NdOp::INDIR_CALL:
  case NdOp::RETURN:
    return true;
  default:
    return false;
  }
}

const LowInstructionBoundary *
boundaryForOp(llvm::ArrayRef<LowOp> Ops,
              llvm::ArrayRef<LowInstructionBoundary> Boundaries,
              size_t OpIndex) {
  auto It = std::upper_bound(
      Boundaries.begin(), Boundaries.end(), OpIndex,
      [](size_t Index, const LowInstructionBoundary &Boundary) {
        return Index < Boundary.FirstOp;
      });
  if (It == Boundaries.begin())
    return nullptr;
  --It;
  const uint64_t First = It->FirstOp;
  if (First > Ops.size() || It->OpCount > Ops.size() - First)
    return nullptr;
  const uint64_t End = First + It->OpCount;
  return OpIndex >= First && OpIndex < End ? &*It : nullptr;
}

/// End of the instruction containing a predicate guard, or zero when
/// this is an ordinary block-level conditional branch.  A LowBlock's boundary
/// metadata uses InstructionGuard authoritatively after structural validation.
/// The legacy vector API retains the conservative control-only same-address
/// rule.
size_t
predicatedInstructionEnd(llvm::ArrayRef<LowOp> Ops,
                         llvm::ArrayRef<LowInstructionBoundary> Boundaries,
                         size_t Guard) {
  if (Guard >= Ops.size() || Ops[Guard].Opcode != NdOp::COND_BR)
    return 0;

  size_t End = 0;
  if (!Boundaries.empty()) {
    const LowInstructionBoundary *Boundary =
        boundaryForOp(Ops, Boundaries, Guard);
    if (!Boundary)
      return 0;
    const bool IsTaggedGuard = hasLowInstructionControlFlag(
        Boundary->ControlFlags, LowInstructionControlFlag::InstructionGuard);
    if (!IsTaggedGuard)
      return 0;
    End = static_cast<size_t>(Boundary->FirstOp + Boundary->OpCount);
    return Guard + 1 < End ? End : 0;
  } else {
    if (Ops[Guard].Addr == 0)
      return 0;
    End = Guard + 1;
    while (End < Ops.size() && Ops[End].Addr == Ops[Guard].Addr)
      ++End;
  }

  for (size_t I = Guard + 1; I < End; ++I)
    if (isInstructionControl(Ops[I].Opcode))
      return End;
  return 0;
}

} // namespace

std::optional<uint64_t>
NdOpEmulator::ConfiguredMISA::operator()(unsigned CSR) const {
  if (CSR == riscv::MISARegister)
    return Value.Bits;
  return Fallback ? Fallback(CSR) : std::nullopt;
}

void NdOpEmulator::setRISCVMISA(riscv::MISAValue Initial,
                                MISALegalizer Legalize) {
  if (isRISCV32(Img.Arch))
    Initial.Bits = uint32_t(Initial.Bits);
  if (auto *State = RISCVMachineCSRReader.target<ConfiguredMISA>()) {
    State->Value = Initial;
    State->Legalize = std::move(Legalize);
    return;
  }
  MachineCSRReader Next = ConfiguredMISA{Initial, std::move(Legalize), {}};
  Next.target<ConfiguredMISA>()->Fallback.swap(RISCVMachineCSRReader);
  RISCVMachineCSRReader.swap(Next);
  if (CSRAccess == MachineCSRAccess::IDs)
    CSRAccess = MachineCSRAccess::IDsAndMISA;
}

void NdOpEmulator::forgetRISCVMISA() {
  if (auto *State = RISCVMachineCSRReader.target<ConfiguredMISA>()) {
    if (CSRAccess == MachineCSRAccess::IDsAndMISA)
      CSRAccess = MachineCSRAccess::IDs;
    auto Prior = std::move(State->Fallback);
    RISCVMachineCSRReader.swap(Prior);
  }
}

void NdOpEmulator::forgetReservations() {
  IntegerReservationKnown = false;
  IntegerReservation.reset();
  MIPSReservationKnown = false;
  MIPSReservation.reset();
}

void NdOpEmulator::reset() {
  forgetReservations();
  forgetRISCVMISA();
  RISCVFCSR.reset();
  PowerPCVSCRSat.reset();
  UnknownBits.clear();
  Registers.clear();
  WideRegisters.clear();
  MemStore.clear();
  MemStoreBytes.clear();
  MXCSR = 0x1f80;
  MXCSRKnown = true;
  LoadLog.clear();
  ReachedIndirectBranchTarget.reset();
  ReachedSourceMode.reset();
  ReachedTargetMode.reset();
  resetX87State();
}

void NdOpEmulator::setRegister(uint64_t RegOff, uint64_t Value) {
  UnknownBits.erase(RegOff);
  if (RegOff == x86reg::FPU_CW || RegOff == x86reg::FPU_SW ||
      (RegOff >= x86reg::ST0 && RegOff <= x86reg::ST7)) {
    X87ContextKnown = false;
    X87PayloadKnown = 0;
  }
  Registers[RegOff] = Value;
  WideRegisters.erase(RegOff);
}

std::optional<uint64_t> NdOpEmulator::getRegister(uint64_t RegOff) const {
  if (!UnknownBits.empty() && UnknownBits.contains(RegOff))
    return std::nullopt;
  auto It = Registers.find(RegOff);
  if (It != Registers.end())
    return It->second;
  return std::nullopt;
}

void NdOpEmulator::setRegisterBytes(uint64_t RegOff,
                                    llvm::ArrayRef<uint8_t> Value) {
  UnknownBits.erase(RegOff);
  if (RegOff == x86reg::FPU_CW || RegOff == x86reg::FPU_SW ||
      (RegOff >= x86reg::ST0 && RegOff <= x86reg::ST7)) {
    X87ContextKnown = false;
    X87PayloadKnown = 0;
  }
  std::vector<uint8_t> Bytes(Value.begin(), Value.end());
  WideRegisters[RegOff] = Bytes;
  uint64_t Low = 0;
  if (!Bytes.empty())
    std::memcpy(&Low, Bytes.data(), std::min(Bytes.size(), sizeof(Low)));
  Registers[RegOff] = Low;
}

std::optional<std::vector<uint8_t>>
NdOpEmulator::getRegisterBytes(uint64_t RegOff) const {
  if (!UnknownBits.empty() && UnknownBits.contains(RegOff))
    return std::nullopt;
  if (auto It = WideRegisters.find(RegOff); It != WideRegisters.end())
    return It->second;
  auto Scalar = Registers.find(RegOff);
  if (Scalar == Registers.end())
    return std::nullopt;
  std::vector<uint8_t> Bytes(sizeof(Scalar->second));
  std::memcpy(Bytes.data(), &Scalar->second, sizeof(Scalar->second));
  return Bytes;
}

bool NdOpEmulator::setMemoryAddressSpaceBase(NdMemoryAddressSpace AddressSpace,
                                             uint64_t Base) {
  if (Img.Arch != Arch::X86 && Img.Arch != Arch::X64)
    return false;
  switch (AddressSpace) {
  case NdMemoryAddressSpace::X86FS:
  case NdMemoryAddressSpace::X86GS:
    MemoryAddressSpaceBases[AddressSpace] = Base;
    return true;
  case NdMemoryAddressSpace::Default:
    return false;
  }
  return false;
}

bool NdOpEmulator::setX86LinearAddressBits(uint8_t LinearAddressBits) {
  if (Img.Arch != Arch::X64 ||
      (LinearAddressBits != 48 && LinearAddressBits != 57))
    return false;
  X86LinearAddressBits = LinearAddressBits;
  return true;
}

bool NdOpEmulator::isX86CanonicalMemoryRange(uint64_t Address,
                                             uint64_t Size) const {
  if (!Size || Size - 1 > UINT64_MAX - Address)
    return false;
  if (Img.Arch == Arch::X86)
    return Address + Size - 1 <= UINT32_MAX;
  if (Img.Arch != Arch::X64 || !X86LinearAddressBits)
    return false;
  const unsigned Bits = *X86LinearAddressBits;
  const uint64_t HighMask = ~((UINT64_C(1) << Bits) - 1);
  const auto IsCanonical = [&](uint64_t Value) {
    return (Value & HighMask) == (((Value >> (Bits - 1)) & 1) ? HighMask : 0);
  };
  return IsCanonical(Address) && IsCanonical(Address + Size - 1);
}

bool NdOpEmulator::setX86ShadowStackContext(uint8_t CurrentPrivilegeLevel,
                                            bool Enabled,
                                            std::optional<uint64_t> SSP) {
  if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64) ||
      CurrentPrivilegeLevel > 3 ||
      (Img.Arch == Arch::X86 && SSP && *SSP > UINT32_MAX))
    return false;
  X86CurrentPrivilegeLevel = CurrentPrivilegeLevel;
  X86ShadowStackPrivilegeLevel = CurrentPrivilegeLevel;
  X86ShadowStackEnabled = Enabled;
  X86ShadowStackPointer = SSP;
  return true;
}

bool NdOpEmulator::setX86EnqueueContext(uint8_t CurrentPrivilegeLevel,
                                        uint32_t IA32Pasid,
                                        uint8_t LinearAddressBits) {
  if (Img.Arch != Arch::X64 || CurrentPrivilegeLevel > 3 ||
      (IA32Pasid & UINT32_C(0x7ff00000)) != 0 ||
      (LinearAddressBits != 48 && LinearAddressBits != 57))
    return false;
  X86CurrentPrivilegeLevel = CurrentPrivilegeLevel;
  X86IA32Pasid = IA32Pasid;
  X86LinearAddressBits = LinearAddressBits;
  return true;
}

uint64_t NdOpEmulator::readOperand(const NdVar &Op) const {
  uint64_t Value;
  readScalarOperand(Op, Value);
  return Value;
}

bool NdOpEmulator::availableOperandBytes(const NdVar &Operand, uint64_t Offset,
                                         uint64_t Bytes) const {
  if (Offset > Operand.Size || Bytes > Operand.Size - Offset)
    return false;
  if (Operand.isConst())
    return true;
  if ((!Operand.isReg() && !Operand.isTemp()) ||
      !Registers.contains(Operand.Offset))
    return false;
  const auto Wide = WideRegisters.find(Operand.Offset);
  const uint64_t Available =
      Wide == WideRegisters.end() ? sizeof(uint64_t) : Wide->second.size();
  return Offset <= Available && Bytes <= Available - Offset;
}

bool NdOpEmulator::knownOperandBytes(const NdVar &Operand, uint64_t Offset,
                                     uint64_t Bytes) const {
  if (!availableOperandBytes(Operand, Offset, Bytes))
    return false;
  if (UnknownBits.empty() || Offset >= sizeof(uint64_t) || !Bytes)
    return true;
  const auto Mask = llvm::maskTrailingOnes<uint64_t>(
      unsigned(std::min<uint64_t>(Bytes, sizeof(uint64_t) - Offset) * 8));
  return !(unknownOperandBits(Operand) & (Mask << (Offset * 8)));
}

std::vector<uint8_t> NdOpEmulator::readOperandBytes(const NdVar &Op) const {
  std::vector<uint8_t> Bytes(Op.Size, 0);
  if (Op.isConst()) {
    if (!Bytes.empty())
      std::memcpy(Bytes.data(), &Op.Offset,
                  std::min(Bytes.size(), sizeof(Op.Offset)));
    return Bytes;
  }
  if (Op.isReg() || Op.isTemp()) {
    if (auto Wide = WideRegisters.find(Op.Offset);
        Wide != WideRegisters.end()) {
      std::copy_n(Wide->second.begin(),
                  std::min(Bytes.size(), Wide->second.size()), Bytes.begin());
      return Bytes;
    }
  }
  const uint64_t Scalar = readOperand(Op);
  if (!Bytes.empty())
    std::memcpy(Bytes.data(), &Scalar, std::min(Bytes.size(), sizeof(Scalar)));
  return Bytes;
}

std::optional<uint64_t>
NdOpEmulator::resolveMemoryAddress(const LowOp &Op, uint64_t Offset) const {
  if (Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
    return Offset;
  auto It = MemoryAddressSpaceBases.find(Op.MemoryAddressSpace);
  if (It == MemoryAddressSpaceBases.end())
    return std::nullopt;
  if (Img.Arch == Arch::X86)
    return (It->second + Offset) & UINT64_C(0xffffffff);
  if (Img.Arch == Arch::X64)
    // FS/GS base addition is modulo 2^64. In particular a negative raw
    // offset may wrap to a valid low canonical linear address. Access owners
    // still validate the complete resolved range and mapped permissions.
    return It->second + Offset;
  if (Offset > UINT64_MAX - It->second)
    return std::nullopt;
  return It->second + Offset;
}

namespace {

// Update the bytes of an existing view and return its scalar mirror.
template <size_t Extent>
uint64_t updateWideRegisterView(std::vector<uint8_t> &Bytes,
                                std::span<const uint8_t, Extent> Value,
                                size_t Width) {
  std::copy_n(Value.begin(), std::min(Width, Value.size()), Bytes.begin());
  if (Value.size() < Width)
    std::fill(Bytes.begin() + Value.size(), Bytes.begin() + Width, 0);
  uint64_t Low = 0;
  if constexpr (Extent != std::dynamic_extent && Extent >= sizeof(Low))
    std::memcpy(&Low, Value.data(), sizeof(Low));
  else
    std::memcpy(&Low, Bytes.data(), std::min(Bytes.size(), sizeof(Low)));
  return Low;
}

} // namespace

void NdOpEmulator::writeOutputBytes(const NdVar &Output,
                                    llvm::ArrayRef<uint8_t> Value) {
  if (!Output.isReg() && !Output.isTemp())
    return;
  if (!UnknownBits.empty())
    setOutputUnknownBits(Output, 0);
  if (Output.isReg()) {
    auto Existing = WideRegisters.find(Output.Offset);
    if (Existing != WideRegisters.end() &&
        (Existing->second.size() > Output.Size ||
         (Output.Size > sizeof(uint64_t) &&
          Existing->second.size() == Output.Size))) {
      Registers[Output.Offset] = updateWideRegisterView(
          Existing->second, std::span(Value.data(), Value.size()), Output.Size);
      return;
    }
    if (Output.Size <= sizeof(uint64_t)) {
      uint64_t Low = 0;
      if (!Value.empty())
        std::memcpy(&Low, Value.data(),
                    std::min<size_t>(Output.Size, Value.size()));
      writeOutput(Output, Low);
      return;
    }
  }
  std::vector<uint8_t> Bytes(Output.Size, 0);
  std::copy_n(Value.begin(), std::min(Bytes.size(), Value.size()),
              Bytes.begin());
  uint64_t Low = 0;
  if (!Bytes.empty())
    std::memcpy(&Low, Bytes.data(), std::min(Bytes.size(), sizeof(Low)));
  Registers[Output.Offset] = Low;
  if (Output.Size > sizeof(Low))
    WideRegisters[Output.Offset] = std::move(Bytes);
  else
    WideRegisters.erase(Output.Offset);
}

std::optional<std::vector<uint8_t>>
NdOpEmulator::loadMemoryBytes(uint64_t Addr, uint16_t Size, bool Wrap32) const {
  if (Size == 0 || Size - 1 > UINT64_MAX - Addr)
    return std::nullopt;
  std::vector<uint8_t> Bytes(Size);
  for (uint16_t I = 0; I < Size; ++I) {
    const uint64_t ByteAddress = Wrap32 ? uint32_t(Addr + I) : Addr + I;
    if (const auto Stored = MemStoreBytes.find(ByteAddress);
        Stored != MemStoreBytes.end()) {
      Bytes[I] = Stored->second;
    } else {
      const Segment *Mapped = Img.getSegmentFor(ByteAddress);
      if (!Mapped || !Mapped->isReadable() || ByteAddress < Mapped->VA)
        return std::nullopt;
      const uint64_t Offset = ByteAddress - Mapped->VA;
      if (Offset >= Mapped->Data.size())
        return std::nullopt;
      Bytes[I] = Mapped->Data[static_cast<size_t>(Offset)];
    }
  }
  return Bytes;
}

std::optional<uint64_t> NdOpEmulator::loadMemory(uint64_t Addr, uint16_t Size,
                                                 bool Wrap32) const {
  if (Size != 1 && Size != 2 && Size != 4 && Size != 8)
    return std::nullopt;
  const auto Bytes = loadMemoryBytes(Addr, Size, Wrap32);
  if (!Bytes)
    return std::nullopt;
  uint64_t Val = 0;
  for (unsigned I = 0; I < Size; ++I)
    Val |= uint64_t((*Bytes)[archLittleEndian(Img.Arch) ? I : Size - 1 - I])
           << (I * 8);
  return Val;
}

bool NdOpEmulator::canWriteMemoryBytes(uint64_t Addr, uint16_t Size,
                                       bool Wrap32) const {
  if (Size == 0 || Size - 1 > UINT64_MAX - Addr)
    return false;
  if (!StrictMode)
    return true;
  for (uint16_t I = 0; I < Size; ++I) {
    const uint64_t ByteAddress = Wrap32 ? uint32_t(Addr + I) : Addr + I;
    const Segment *Mapped = Img.getSegmentFor(ByteAddress);
    if (!Mapped || !Mapped->isWritable() || ByteAddress < Mapped->VA ||
        ByteAddress - Mapped->VA >= Mapped->Size)
      return false;
  }
  return true;
}

bool NdOpEmulator::storeMemoryBytes(uint64_t Addr,
                                    llvm::ArrayRef<uint8_t> Value,
                                    bool Wrap32) {
  if (Value.empty() || Value.size() > UINT16_MAX)
    return false;
  const uint16_t Size = static_cast<uint16_t>(Value.size());
  if (!canWriteMemoryBytes(Addr, Size, Wrap32))
    return false;
  if (!MemStore.contains(Addr) && MemStore.size() >= StoreLimit) {
    // A dropped store leaves whatever was underneath it visible to the next
    // load of the same address, so it is not a missing write but a wrong read
    // waiting to happen.  The bound stays; what changes is that a caller can
    // find out it was reached.
    ++Skips.DroppedStores;
    return false;
  }
  uint64_t Low = 0;
  std::memcpy(&Low, Value.data(), std::min<size_t>(Value.size(), sizeof(Low)));
  // All committed ordinary writes share this owner, including partial and
  // vector stores. Comparing the granule rather than the old word detects ABA.
  if (IntegerReservation) {
    const auto [Start, Count] = *IntegerReservation;
    if (Addr < Start ? Start - Addr < Size : Addr - Start < Count)
      IntegerReservation.reset();
  }
  if (MIPSReservation) {
    const uint64_t Span =
        std::max<uint64_t>(*MIPSReservationGranule, MIPSReservation->Bytes);
    const uint64_t Block = MIPSReservation->Address & ~(Span - 1);
    for (uint16_t I = 0; I < Size; ++I) {
      const uint64_t Byte = Wrap32 ? uint32_t(Addr + I) : Addr + I;
      if (Byte >= Block && Byte - Block < Span) {
        MIPSReservation.reset();
        break;
      }
    }
  }
  MemStore[Addr] = Low;
  for (uint16_t I = 0; I < Size; ++I)
    MemStoreBytes[Wrap32 ? uint32_t(Addr + I) : Addr + I] = Value[I];
  return true;
}

bool NdOpEmulator::storeMemory(uint64_t Addr, uint16_t Size, uint64_t Value,
                               bool Wrap32) {
  if (Size != 1 && Size != 2 && Size != 4 && Size != 8)
    return false;
  std::array<uint8_t, sizeof(Value)> Bytes{};
  for (unsigned I = 0; I < Size; ++I)
    Bytes[archLittleEndian(Img.Arch) ? I : Size - 1 - I] =
        uint8_t(Value >> (I * 8));
  return storeMemoryBytes(Addr, llvm::ArrayRef(Bytes).take_front(Size), Wrap32);
}

void NdOpEmulator::setCallPreservedRegisters(std::vector<uint64_t> Regs) {
  CallPreservedRegs = std::move(Regs);
  std::sort(CallPreservedRegs.begin(), CallPreservedRegs.end());
  StepOverCalls = true;
}

void NdOpEmulator::clobberVolatileRegisters() {
  forgetReservations();
  // An unknown callee may change MXCSR status. Do not publish the stale word
  // as an authenticated input to an explicit FP state operation.
  MXCSRKnown = false;
  X87ContextKnown = false;
  X87PayloadKnown = 0;
  X86ShadowStackEnabled.reset();
  X86ShadowStackPointer.reset();
  for (auto It = Registers.begin(); It != Registers.end();) {
    // The stack pointer, frame pointer, and callee-saved registers (declared by
    // the caller) survive a call by ABI; every other register (caller-saved
    // GPRs, the return-value register, the link register, vector registers) may
    // be overwritten, so its cached value is no longer trustworthy afterward.
    bool Preserved = std::binary_search(CallPreservedRegs.begin(),
                                        CallPreservedRegs.end(), It->first);
    if (Preserved)
      ++It;
    else {
      if (!UnknownBits.empty())
        UnknownBits.erase(It->first);
      It = Registers.erase(It);
    }
  }
  for (auto It = WideRegisters.begin(); It != WideRegisters.end();) {
    if (!Registers.count(It->first))
      It = WideRegisters.erase(It);
    else
      ++It;
  }
}

bool NdOpEmulator::step(const LowOp &Op) { return stepImpl(Op, {}); }

bool NdOpEmulator::stepWithAArch64ScalarCPA(const LowOp &Op,
                                            AArch64ScalarCPAControl Checks) {
  return stepImpl(Op, {}, OrderedAlignment::Natural, Checks);
}

bool NdOpEmulator::stepWithAArch64OrderedQuadwordSCTLR(const LowOp &Op,
                                                       uint64_t SCTLR) {
  const auto Alignment =
      SCTLR & (kAddressMemorySCTLRAlign | kAddressMemorySCTLRnAA);
  return stepImpl(Op, {},
                  Alignment == kAddressMemorySCTLRnAA
                      ? OrderedAlignment::UnalignedQuadword
                      : OrderedAlignment::Natural);
}

bool NdOpEmulator::stepWithAArch64LSE2OrderedSCTLR(const LowOp &Op,
                                                   uint64_t SCTLR) {
  if (SCTLR & kAddressMemorySCTLRAlign)
    return step(Op);
  return stepImpl(Op, {},
                  SCTLR & kAddressMemorySCTLRnAA
                      ? OrderedAlignment::Any
                      : OrderedAlignment::WithinGranule);
}

bool NdOpEmulator::stepImpl(const LowOp &Op, llvm::ArrayRef<LowOp> Following,
                            OrderedAlignment Alignment,
                            std::optional<AArch64ScalarCPAControl> CPAChecks) {
  if (X87ContextKnown && Op.Output.isReg() &&
      ((Op.Output.Size == 10 && Op.Output.Offset >= x86reg::ST0 &&
        Op.Output.Offset <= x86reg::ST7) ||
       Op.Output.Offset == x86reg::FPU_CW ||
       Op.Output.Offset == x86reg::FPU_SW))
    return false;
  if (Op.Opcode == NdOp::INTRINSIC)
    return stepIntrinsic(Op, Following, Alignment, CPAChecks);
  if (Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
      !MIPSReservationGranule && UnknownBits.empty()) {
    // Ordinary scalar operations can bypass the architectural-state frame.
    switch (Op.Opcode) {
#include "NdOpEmulatorScalarCases.inc"
    default:
      break;
    }
  }
  return stepWithState(Op, Following, Alignment, CPAChecks);
}

// Take both inputs before writing the result, including a self shuffle.
// PERMD and PERM2F128 can read across 128-bit lane boundaries.
static std::vector<uint8_t> shuffleX86Lanes(Intrinsic Id,
                                            llvm::ArrayRef<uint8_t> Left,
                                            llvm::ArrayRef<uint8_t> Right,
                                            unsigned Immediate) {
  std::vector<uint8_t> Result(Left.size());
  if (Id == Intrinsic::Permd) {
    // LowIR carries the index vector first. Each little-endian dword
    // selects a source word by its low bits.
    const unsigned Mask = Left.size() / 4 - 1;
    for (unsigned I = 0; I < Result.size(); I += 4)
      std::copy_n(Right.begin() + 4 * (Left[I] & Mask), 4, Result.begin() + I);
    return Result;
  }
  if (Id == Intrinsic::Perm2f128) {
    for (unsigned Half = 0; Half < 2; ++Half) {
      const unsigned Field = Immediate >> (4 * Half);
      if (!(Field & 8)) {
        const auto Source = Field & 2 ? Right : Left;
        std::copy_n(Source.begin() + 16 * (Field & 1), 16,
                    Result.begin() + 16 * Half);
      }
    }
    return Result;
  }
  for (unsigned Lane = 0; Lane < Result.size(); Lane += 16) {
    const auto A = Left.slice(Lane, 16);
    const auto B = Right.slice(Lane, 16);
    for (unsigned I = 0; I < 16; ++I) {
      if (Id == Intrinsic::Pshufb) {
        Result[Lane + I] = B[I] & 0x80 ? 0 : A[B[I] & 15];
      } else if (Id == Intrinsic::Palignr) {
        const unsigned Source = Immediate + I;
        Result[Lane + I] = Source < 16   ? B[Source]
                           : Source < 32 ? A[Source - 16]
                                         : 0;
      } else if (Id == Intrinsic::Shufps) {
        const unsigned Word = (Immediate >> ((I / 4) * 2)) & 3;
        Result[Lane + I] = (I < 8 ? A : B)[Word * 4 + I % 4];
      } else {
        const bool High =
            Id == Intrinsic::Unpckhps || Id == Intrinsic::Unpckhpd;
        const unsigned Width =
            Id == Intrinsic::Unpckhpd || Id == Intrinsic::Unpcklpd ? 8 : 4;
        const unsigned Element = I / Width;
        const unsigned Source =
            (High ? 8 : 0) + (Element / 2) * Width + I % Width;
        Result[Lane + I] = (Element & 1 ? B : A)[Source];
      }
    }
  }
  return Result;
}

// Keep the target-specific intrinsic tables out of the ordinary scalar path.
LLVM_ATTRIBUTE_NOINLINE bool
NdOpEmulator::stepIntrinsic(const LowOp &Op, llvm::ArrayRef<LowOp> Following,
                            OrderedAlignment Alignment,
                            std::optional<AArch64ScalarCPAControl> CPAChecks) {
  // These register-only executors validate their operands and memory tags.
  if (Op.NumInputs && Op.Inputs[0].isConst()) {
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
    if (const auto Shuffle = x86RegisterShuffle(Id)) {
      const auto Vector = [](const NdVar &V) {
        return V.isReg() || V.isTemp();
      };
      if (Op.Inputs[0].Offset != static_cast<uint64_t>(Id) ||
          !Shuffle->matches(Op, Img.Arch, Vector,
                            [](const NdVar &V) { return V.Offset; }) ||
          !knownOperandBytes(Op.Inputs[1], 0, Op.Output.Size) ||
          !knownOperandBytes(Op.Inputs[2], 0, Op.Output.Size))
        return false;
      writeOutputBytes(
          Op.Output,
          shuffleX86Lanes(Id, readOperandBytes(Op.Inputs[1]),
                          readOperandBytes(Op.Inputs[2]),
                          Shuffle->Immediate ? Op.Inputs[3].Offset : 0));
      return true;
    }
    switch (Id) {
    case Intrinsic::X86_SaddSat:
    case Intrinsic::X86_UaddSat:
    case Intrinsic::X86_SsubSat:
    case Intrinsic::X86_UsubSat: {
      // The lifter emits one operation per byte or word lane.
      const unsigned Width = Op.Output.Size;
      if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64) ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          (!Op.Output.isReg() && !Op.Output.isTemp()) ||
          (Width != 1 && Width != 2) || Op.NumInputs != 3 ||
          Op.Inputs[0].Size != 2 ||
          Op.Inputs[0].Offset != static_cast<uint64_t>(Id) ||
          Op.Inputs[1].Size != Width || Op.Inputs[2].Size != Width ||
          !knownOperandBytes(Op.Inputs[1], 0, Width) ||
          !knownOperandBytes(Op.Inputs[2], 0, Width))
        return false;
      const llvm::APInt A(Width * 8, readOperand(Op.Inputs[1]));
      const llvm::APInt B(Width * 8, readOperand(Op.Inputs[2]));
      const bool Signed =
          Id == Intrinsic::X86_SaddSat || Id == Intrinsic::X86_SsubSat;
      const bool Add =
          Id == Intrinsic::X86_SaddSat || Id == Intrinsic::X86_UaddSat;
      const auto Result = Add ? (Signed ? A.sadd_sat(B) : A.uadd_sat(B))
                              : (Signed ? A.ssub_sat(B) : A.usub_sat(B));
      writeOutput(Op.Output, Result.getZExtValue());
      return true;
    }
    case Intrinsic::RISCVHPMRead:
      return executeRISCVHPMCounter(Op);
#define NEVERD_RISCV_COUNTER(Name, ...)                                        \
  case Intrinsic::Name:                                                        \
    return executeRISCVCounter(Op, *riscv::counterRead(Intrinsic::Name));
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"
#define NEVERD_RISCV_MACHINE_READ(Name, Value, Text)                           \
  case Intrinsic::Name:                                                        \
    return executeRISCVMachineCSR<Intrinsic::Name>(Op);
#define NEVERD_RISCV_COUNTER_UPDATE(Name, ...)                                 \
  case Intrinsic::Name:                                                        \
    return executeMachineCounterUpdate(Op, Id);
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
#define NEVERD_PPC_VMX(Name, ...)                                              \
  case Intrinsic::Name:                                                        \
    return executePowerPCVMX(Op, *ppc::vmxBinaryForm(Intrinsic::Name));
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.def"
    default:
      break;
    }
  }
  if (isLowRawAnalysisOperation(Op) || isLowArchitecturalValue(Op))
    return false;
  return stepWithState(Op, Following, Alignment, CPAChecks);
}

bool NdOpEmulator::stepWithState(
    const LowOp &Op, llvm::ArrayRef<LowOp> Following,
    OrderedAlignment Alignment,
    std::optional<AArch64ScalarCPAControl> CPAChecks) {
  // Callers can construct LowOps with an unknown address space directly.
  if (!isKnownMemoryAddressSpace(Op.MemoryAddressSpace))
    return false;
  if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs && Op.Inputs[0].isConst()) {
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
    if (const auto E = spu::effect(Id)) {
      if (!E->matches(Img.Arch, Op, [](const NdVar &V) { return V.Offset; }) ||
          isAddressProvenance(Op.Inputs[0].Provenance))
        return false;
      if (Id == Intrinsic::SPUStackPointer) {
        const auto SP =
            NdVar::reg(spu::word(spu::kStackRegister), spu::kWordBytes);
        if ((!Op.Output.isReg() && !Op.Output.isTemp()) ||
            !knownOperandBytes(SP, 0, spu::kWordBytes))
          return false;
        writeOutput(Op.Output, static_cast<uint32_t>(readOperand(SP)));
        return true;
      }
      if (Id == Intrinsic::SPUEntryRegister) {
        if ((!Op.Output.isReg() && !Op.Output.isTemp()) ||
            isAddressProvenance(Op.Inputs[1].Provenance))
          return false;
        const unsigned R = Op.Inputs[1].Offset;
        spu::Quadword Bytes{};
        for (unsigned I = 0; I < spu::kWordsPerRegister; ++I) {
          auto V = NdVar::reg(spu::word(R, I), spu::kWordBytes);
          if (!knownOperandBytes(V, 0, spu::kWordBytes))
            return false;
          llvm::support::endian::write32le(
              Bytes.data() + (spu::kWordsPerRegister - 1 - I) * spu::kWordBytes,
              static_cast<uint32_t>(readOperand(V)));
        }
        writeOutputBytes(Op.Output, Bytes);
        return true;
      }
      if (E->accessesLocalStore()) {
        const auto &Offset = Op.Inputs[1];
        if (!knownOperandBytes(Offset, 0, spu::kWordBytes) ||
            (readOperand(Offset) & ~uint64_t{spu::kQuadwordMask}))
          return false;
        const bool Store = Id == Intrinsic::SPUStoreQuadword;
        if (Store ? !knownOperandBytes(Op.Inputs[2], 0, spu::kQuadwordBytes)
                  : (!Op.Output.isReg() && !Op.Output.isTemp()))
          return false;
        LowOp Access = Op;
        Access.Opcode = Store ? NdOp::STORE : NdOp::LOAD;
        Access.NumInputs = 0;
        Access.addInput(Offset);
        if (Store)
          Access.addInput(Op.Inputs[2]);
        return Store ? executeStore(Access) : executeLoad(Access);
      }
      if (Id == Intrinsic::SPUHaltIf) {
        const auto &Halt = Op.Inputs[1];
        return !isAddressProvenance(Halt.Provenance) &&
               knownOperandBytes(Halt, 0, spu::kWordBytes) &&
               static_cast<uint32_t>(readOperand(Halt)) == 0;
      }
      if (E->LaneBytes) {
        auto Status = getRegisterBytes(spu::kFPSCR);
        spu::ArithmeticInputs Operands{};
        if ((!Op.Output.isReg() && !Op.Output.isTemp()) || !Status ||
            E->Selector || E->Quadwords > Operands.size())
          return false;
        for (unsigned I = 0; I < E->Quadwords; ++I) {
          const auto &Input = Op.Inputs[1 + I];
          if ((!Input.isReg() && !Input.isTemp() && !Input.isConst()) ||
              !knownOperandBytes(Input, 0, spu::kQuadwordBytes))
            return false;
          const auto Bytes = readOperandBytes(Input);
          llvm::copy(Bytes, Operands[I].begin());
        }
        spu::Quadword Result;
        if (!spu::evaluateArithmetic(*E, Operands, Result, *Status))
          return false;
        writeOutputBytes(Op.Output, Result);
        setRegisterBytes(spu::kFPSCR, *Status);
        return true;
      }
      // No environment is available for external registers, device
      // transactions, synchronization or stop signals.
      if (Id != Intrinsic::SPUReadFPSCR && Id != Intrinsic::SPUWriteFPSCR &&
          Id != Intrinsic::SPURaiseFPSCR)
        return false;
      if (Id == Intrinsic::SPUReadFPSCR) {
        const auto Bytes = getRegisterBytes(spu::kFPSCR);
        if ((!Op.Output.isReg() && !Op.Output.isTemp()) || !Bytes ||
            Bytes->size() != spu::kQuadwordBytes)
          return false;
        writeOutputBytes(Op.Output, *Bytes);
        return true;
      }
      const auto &Data = Op.Inputs[1];
      if ((!Data.isReg() && !Data.isTemp() && !Data.isConst()) ||
          !knownOperandBytes(Data, 0, spu::kQuadwordBytes))
        return false;
      auto Bytes = readOperandBytes(Data);
      if (Id == Intrinsic::SPURaiseFPSCR) {
        const auto Old = getRegisterBytes(spu::kFPSCR);
        if (!Old || Old->size() != Bytes.size())
          return false;
        for (unsigned I = 0; I < Bytes.size(); ++I)
          Bytes[I] |= (*Old)[I];
      }
      setRegisterBytes(spu::kFPSCR, Bytes);
      return true;
    }
    if (const auto D = ppc::fixedPoint(Id))
      return executePowerPCFixedPoint(Op, *D, Following);
    if (riscv::isMISAUpdate(Id))
      return executeMISAUpdate(Op, Id);
  }
  if (MIPSReservationGranule) {
    if (Op.NumInputs > std::size(Op.Inputs))
      return false;
    const bool Scalar =
        Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
        Op.Inputs[0].isConst() &&
        mips::isScalarIntrinsic(static_cast<Intrinsic>(Op.Inputs[0].Offset));
    // Missing inputs in lenient constant recovery must not manufacture a
    // known address/data value before LL/SC sees it. Scalar owners retain
    // their narrower observed-byte rules, including a known-failed SC.
    if (!Scalar)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (!knownOperandBytes(Op.Inputs[I], 0, Op.Inputs[I].Size))
          return false;
  }
  if (!UnknownBits.empty()) {
    if (Op.NumInputs > std::size(Op.Inputs))
      return false;
    bool ObservesUnknown = false;
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      ObservesUnknown |= unknownOperandBits(Op.Inputs[I]) != 0;
    if (ObservesUnknown) {
      // MIPS merge loads and pure scalar transports can overwrite or discard
      // unknown bits. Their owners validate the shape and exact observed view.
      if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
          Op.Inputs[0].isConst() &&
          mips::isScalarIntrinsic(static_cast<Intrinsic>(Op.Inputs[0].Offset)))
        return executeMIPSScalar(Op);
      switch (Op.Opcode) {
      case NdOp::INT_RIGHT: {
        const auto &Value = Op.Inputs[0], &Count = Op.Inputs[1];
        if (Op.NumInputs != 2 || !Value.Size || Value.Size > 8 ||
            Op.Output.Size != Value.Size ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            (!Op.Output.isReg() && !Op.Output.isTemp()) || !Count.Size ||
            Count.Size > 8 || !availableOperandBytes(Value, 0, Value.Size) ||
            !knownOperandBytes(Count, 0, Count.Size))
          return false;
        const uint64_t Shift = readOperand(Count);
        if (Shift >= 8u * Value.Size)
          writeOutput(Op.Output, 0);
        else
          writeOutput(Op.Output, readOperand(Value) >> Shift,
                      unknownOperandBits(Value) >> Shift);
        return true;
      }
      case NdOp::INT_AND:
      case NdOp::INT_OR: {
        const auto &A = Op.Inputs[0], &B = Op.Inputs[1];
        if (Op.NumInputs != 2 || !A.Size || A.Size > 8 || B.Size != A.Size ||
            Op.Output.Size != A.Size || !availableOperandBytes(A, 0, A.Size) ||
            !availableOperandBytes(B, 0, B.Size))
          return false;
        const uint64_t X = readOperand(A), Y = readOperand(B);
        const uint64_t U = unknownOperandBits(A), V = unknownOperandBits(B);
        const bool And = Op.Opcode == NdOp::INT_AND;
        const uint64_t Unknown = And ? (U & (Y | V)) | (V & (X | U))
                                     : (U & (~Y | V)) | (V & (~X | U));
        writeOutput(Op.Output, And ? X & Y : X | Y, Unknown);
        return true;
      }
      case NdOp::SELECT:
        return executeMisc(Op);
      case NdOp::COPY:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::SUBBYTES:
      case NdOp::CONCAT:
        return executeUncertainScalarCopy(Op);
      default:
        return false;
      }
    }
  }
  if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs > 0 &&
      Op.Inputs[0].isConst()) {
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
    // There is no normal successor for an exception opcode. A handler and
    // its eventual return are outside this interpreter's execution model.
    if (Id == Intrinsic::M68KInstructionException)
      return false;
    if (m68k::isFieldByte(Id)) {
      if (!m68k::validFieldByte(Op, Img.Arch) ||
          !knownOperandBytes(Op.Inputs[2], 0, 1))
        return false;
      const bool Load = Id == Intrinsic::M68KLoadFieldByte;
      if (!readOperand(Op.Inputs[2])) {
        if (Load)
          writeOutput(Op.Output, 0);
        return true;
      }
      if (!knownOperandBytes(Op.Inputs[1], 0, Op.Inputs[1].Size))
        return false;
      const auto Addr = resolveMemoryAddress(Op, readOperand(Op.Inputs[1]));
      if (!Addr)
        return false;
      if (!Load)
        return knownOperandBytes(Op.Inputs[3], 0, 1) &&
               canWriteMemoryBytes(*Addr, 1) &&
               storeMemory(*Addr, 1, readOperand(Op.Inputs[3]));
      const auto Byte = loadMemory(*Addr, 1);
      if (!Byte)
        return false;
      writeOutput(Op.Output, *Byte);
      return true;
    }
    if (Id == Intrinsic::M68KTestAndSet) {
      const auto Memory = lowIntrinsicMemoryOperands(Op);
      if (Img.Arch != Arch::M68K || !Memory.Complete ||
          !knownOperandBytes(*Memory.Address, 0, Memory.Address->Size))
        return false;
      const auto Addr = resolveMemoryAddress(Op, readOperand(*Memory.Address));
      if (!Addr || !canWriteMemoryBytes(*Addr, Memory.AccessSize))
        return false;
      const auto Old = loadMemory(*Addr, Memory.AccessSize);
      if (!Old ||
          !storeMemory(*Addr, Memory.AccessSize, *Old | m68k::kTestAndSetMask))
        return false;
      writeOutput(Op.Output, *Old);
      return true;
    }
    if (m68k::hasTrapPredicate(Id))
      return m68k::validTrap(Op, Img.Arch) &&
             knownOperandBytes(Op.Inputs[1], 0, 1) &&
             !readOperand(Op.Inputs[1]);
    if (mips::isScalarIntrinsic(Id))
      return executeMIPSScalar(Op);
    if (isAArch64WritebackMemoryIntrinsic(Id)) {
      if (Img.Arch != Arch::AArch64 ||
          !lowAArch64WritebackMemoryShapeIsValid(Op))
        return false;
      const auto Instruction = *aarch64WritebackMemoryInstruction(
          Op.Inputs[kWritebackWordOperand + 1].Offset);
      const auto &Base = Op.Inputs[kWritebackBaseOperand + 1];
      if (!knownOperandBytes(Base, 0, Base.Size))
        return false;
      const uint64_t OriginalBase = readOperand(Base);
      uint64_t Index = 0;
      if (Instruction.isStructure() && Instruction.hasRegisterIndex()) {
        const auto &Input = Op.Inputs[kStructureIndexOperand + 1];
        if (!knownOperandBytes(Input, 0, Input.Size))
          return false;
        Index = readOperand(Input);
      }
      const auto Updated = Instruction.completedBase(OriginalBase, Index);
      const auto Access = Instruction.accessAddress(OriginalBase);
      if (!Updated || !Access ||
          !Instruction.controlIndependentSpan(OriginalBase, Index))
        return false;
      const uint64_t Address = *Access;
      if (Instruction.isStructure()) {
        const auto Structure = Instruction.structure();
        std::vector<std::vector<uint8_t>> Values(
            Structure.vectors(),
            std::vector<uint8_t>(kAddressMemoryVectorBytes, 0));
        if (!Structure.isLoad() || Structure.laneLoad())
          for (unsigned I = 0; I != Values.size(); ++I) {
            const auto &Input = Op.Inputs[kStructureDataOperand + I + 1];
            if (!knownOperandBytes(Input, 0, Input.Size))
              return false;
            Values[I] = readOperandBytes(Input);
          }
        const auto Outputs = Structure.isLoad()
                                 ? lowAArch64WritebackOutputs(Op, Following)
                                 : std::optional<std::vector<NdVar>>{};
        if (Structure.isLoad() && !Outputs)
          return false;
        std::vector<uint8_t> Bytes(Structure.totalAccessBytes());
        if (Structure.isLoad()) {
          const auto Loaded = loadMemoryBytes(Address, Bytes.size());
          if (!Loaded)
            return false;
          Bytes = *Loaded;
        } else {
          for (unsigned I = 0; I != Bytes.size(); ++I) {
            const auto *Mapped = Img.getSegmentFor(Address + I);
            if (!Mapped || !Mapped->isWritable() || Address + I < Mapped->VA ||
                Address + I - Mapped->VA >= Mapped->Size)
              return false;
          }
        }
        for (unsigned I = 0; I != Bytes.size() / Structure.ElementBytes; ++I) {
          auto Data = Values[Structure.memoryVector(I)].begin() +
                      Structure.memoryVectorByte(I);
          auto Memory = Bytes.begin() + I * Structure.ElementBytes;
          if (Structure.isLoad())
            std::copy_n(Memory, Structure.ElementBytes, Data);
          else
            std::copy_n(Data, Structure.ElementBytes, Memory);
        }
        std::array<uint8_t, kAddressMemoryPointerBytes> CompletedBase;
        writeLE<uint64_t>(CompletedBase.data(), *Updated);
        if (!Structure.isLoad()) {
          if (!storeMemoryBytes(Address, Bytes))
            return false;
          writeOutputBytes(Op.Output, CompletedBase);
          return true;
        }
        if (Structure.Replicate)
          for (auto &Value : Values)
            for (unsigned I = Structure.ElementBytes;
                 I < Structure.vectorBytes(); I += Structure.ElementBytes)
              std::copy_n(Value.begin(), Structure.ElementBytes,
                          Value.begin() + I);
        for (unsigned I = 0; I != Values.size(); ++I)
          writeOutputBytes((*Outputs)[I], Values[I]);
        writeOutputBytes((*Outputs)[Values.size()], CompletedBase);
        if (CollectLoads &&
            static_cast<int>(LoadLog.size()) < limits::kMaxLoadRecords)
          LoadLog.push_back({Address, static_cast<uint16_t>(Bytes.size())});
        return true;
      }
      if (Instruction.isPair()) {
        if (Instruction.isLoad()) {
          const auto Outputs = lowAArch64WritebackOutputs(Op, Following);
          if (!Outputs)
            return false;
          const auto Bytes =
              loadMemoryBytes(Address, Instruction.totalAccessBytes());
          if (!Bytes)
            return false;
          for (unsigned I = 0; I != kPairValues; ++I) {
            const unsigned Begin = I * Instruction.accessBytes();
            const auto First = Bytes->begin() + Begin;
            const auto Last = First + Instruction.accessBytes();
            std::vector<uint8_t> Value(
                (*Outputs)[I].Size,
                Instruction.operation().Signed &&
                        (*(Last - 1) & kWritebackByteSignBit)
                    ? kWritebackByteMask
                    : 0);
            std::copy(First, Last, Value.begin());
            writeOutputBytes((*Outputs)[I], Value);
          }
          std::array<uint8_t, kAddressMemoryPointerBytes> CompletedBase;
          writeLE<uint64_t>(CompletedBase.data(), *Updated);
          writeOutputBytes((*Outputs)[kPairBaseIndex], CompletedBase);
          if (CollectLoads &&
              static_cast<int>(LoadLog.size()) < limits::kMaxLoadRecords)
            LoadLog.push_back({Address, static_cast<uint16_t>(
                                            Instruction.totalAccessBytes())});
          return true;
        }
        const auto &First = Op.Inputs[kWritebackDataOperand + 1];
        const auto &Second = Op.Inputs[kPairSecondDataOperand + 1];
        if (!knownOperandBytes(First, 0, First.Size) ||
            !knownOperandBytes(Second, 0, Second.Size))
          return false;
        for (unsigned I = 0; I != Instruction.totalAccessBytes(); ++I) {
          const auto *Mapped = Img.getSegmentFor(Address + I);
          if (!Mapped || !Mapped->isWritable() || Address + I < Mapped->VA ||
              Address + I - Mapped->VA >= Mapped->Size)
            return false;
        }
        auto Bytes = readOperandBytes(First);
        Bytes.resize(Instruction.accessBytes());
        const auto Next = readOperandBytes(Second);
        Bytes.insert(Bytes.end(), Next.begin(),
                     Next.begin() + Instruction.accessBytes());
        if (!storeMemoryBytes(Address, Bytes))
          return false;
        std::array<uint8_t, kAddressMemoryPointerBytes> CompletedBase;
        writeLE<uint64_t>(CompletedBase.data(), *Updated);
        writeOutputBytes(Op.Output, CompletedBase);
        return true;
      }
      if (Instruction.isVector() && Instruction.isLoad()) {
        const auto Outputs = lowAArch64WritebackOutputs(Op, Following);
        if (!Outputs)
          return false;
        const auto Bytes = loadMemoryBytes(Address, Instruction.accessBytes());
        if (!Bytes)
          return false;
        std::vector<uint8_t> Value(kAddressMemoryVectorBytes, 0);
        std::copy(Bytes->begin(), Bytes->end(), Value.begin());
        std::array<uint8_t, kAddressMemoryPointerBytes> CompletedBase;
        writeLE<uint64_t>(CompletedBase.data(), *Updated);
        writeOutputBytes((*Outputs)[kWritebackValueIndex], Value);
        writeOutputBytes((*Outputs)[kWritebackBaseIndex], CompletedBase);
        if (CollectLoads &&
            static_cast<int>(LoadLog.size()) < limits::kMaxLoadRecords)
          LoadLog.push_back(
              {Address, static_cast<uint16_t>(Instruction.accessBytes())});
        return true;
      }
      std::vector<uint8_t> Result(Op.Output.Size, 0);
      if (!Instruction.isLoad()) {
        const auto &Data = Op.Inputs[kWritebackDataOperand + 1];
        if (!knownOperandBytes(Data, 0, Data.Size))
          return false;
        for (unsigned I = 0; I != Instruction.accessBytes(); ++I) {
          const auto *Mapped = Img.getSegmentFor(Address + I);
          if (!Mapped || !Mapped->isWritable() || Address + I < Mapped->VA ||
              Address + I - Mapped->VA >= Mapped->Size)
            return false;
        }
        auto Bytes = readOperandBytes(Data);
        Bytes.resize(Instruction.accessBytes());
        if (!storeMemoryBytes(Address, Bytes))
          return false;
        writeLE<uint64_t>(Result.data(), *Updated);
      } else {
        const auto Bytes = loadMemoryBytes(Address, Instruction.accessBytes());
        if (!Bytes)
          return false;
        const auto Operation = Instruction.adjustment().operation();
        // The encoded W form zeroes the upper X half after its signed result.
        std::fill_n(Result.begin(), Operation.ResultBytes,
                    Operation.Signed && (Bytes->back() & kWritebackByteSignBit)
                        ? kWritebackByteMask
                        : 0);
        std::copy(Bytes->begin(), Bytes->end(), Result.begin());
        writeLE<uint64_t>(Result.data() + kAddressMemoryPointerBytes, *Updated);
        if (CollectLoads &&
            static_cast<int>(LoadLog.size()) < limits::kMaxLoadRecords)
          LoadLog.push_back(
              {Address, static_cast<uint16_t>(Instruction.accessBytes())});
      }
      writeOutputBytes(Op.Output, Result);
      return true;
    }
    if (isAArch64AddressMemoryIntrinsic(Id)) {
      if (Img.Arch != Arch::AArch64 || !lowAArch64AddressMemoryShapeIsValid(Op))
        return false;
      const auto &Base = Op.Inputs[kAddressMemoryBaseOperand + 1];
      const auto &Index = Op.Inputs[kAddressMemoryIndexOperand + 1];
      const auto Known = [&](const NdVar &Input) {
        return knownOperandBytes(Input, 0, Input.Size);
      };
      if (!Known(Base) || !Known(Index))
        return false;
      const auto Instruction = aarch64AddressMemoryInstruction(
          Op.Inputs[kAddressMemoryWordOperand + 1].Offset);
      const auto Address = Instruction->controlIndependentAddress(
          readOperand(Base), readOperand(Index));
      if (!Address)
        return false;
      const unsigned Width = Instruction->accessBytes();
      if (isAArch64OrderedUnscaledMemoryEncoding(Instruction->Word) &&
          *Address % Width) {
        if (Alignment == OrderedAlignment::Natural ||
            (Alignment == OrderedAlignment::UnalignedQuadword &&
             Width != kAddressMemoryVectorBytes) ||
            (Alignment == OrderedAlignment::WithinGranule &&
             *Address % kAddressMemoryOrderedGranuleBytes >
                 kAddressMemoryOrderedGranuleBytes - Width))
          return false;
      }
      if (!Instruction->isLoad()) {
        const auto &Data = Op.Inputs[kAddressMemoryDataOperand + 1];
        if (!Known(Data))
          return false;
        // Use the finite memory owner directly: lenient mode cannot turn a
        // refused original store into a successful no-op.
        for (unsigned I = 0; I != Instruction->accessBytes(); ++I) {
          const auto *Mapped = Img.getSegmentFor(*Address + I);
          if (!Mapped || !Mapped->isWritable() || *Address + I < Mapped->VA ||
              *Address + I - Mapped->VA >= Mapped->Size)
            return false;
        }
        return storeMemoryBytes(*Address, readOperandBytes(Data));
      }
      const auto Value = loadMemoryBytes(*Address, Instruction->accessBytes());
      if (!Value)
        return false;
      if (CollectLoads &&
          static_cast<int>(LoadLog.size()) < limits::kMaxLoadRecords)
        LoadLog.push_back(
            {*Address, static_cast<uint16_t>(Instruction->accessBytes())});
      writeOutputBytes(Op.Output, *Value);
      return true;
    }
    if (isX86SystemStateIntrinsic(Id)) {
      if (Id == Intrinsic::CetSetssbsy)
        return executeIntrinsic(Op);
      switch (x86SystemStateContract(Id).Kind) {
      case X86SystemStateKind::ShadowAdvance:
      case X86SystemStateKind::ShadowTokenCarry:
      case X86SystemStateKind::ShadowSave:
        return executeIntrinsic(Op);
      case X86SystemStateKind::LockedLogic:
      case X86SystemStateKind::Enqueue:
      case X86SystemStateKind::DirectStore:
      case X86SystemStateKind::DirectStore64B:
      case X86SystemStateKind::StreamStore128:
        // These bounded memory executors validate the shared operand contract,
        // including FS/GS, before touching the ordinary BinaryImage projection.
        return executeIntrinsic(Op);
      default:
        return false;
      }
    }
    if (isX86CompactMemory(Id) || Id == Intrinsic::X86FourSourceMemory)
      return executeIntrinsic(Op);
    // A scalar tracer has neither CPL/CR4/CPUID state nor a guest TLB.  Even a
    // structurally valid invalidation or MSR access must therefore stop here
    // rather than pretending the architectural state transition succeeded.
    if (isX86BoundedLeafIntrinsic(Id) || isX86BoundedLeafPending(Id) ||
        isX86SgxIntrinsic(Id) || Id == Intrinsic::X86Invalidate ||
        Id == Intrinsic::X86MsrAccess || Id == Intrinsic::X86HleState ||
        isX86VirtualizationIntrinsic(Id))
      return false;
  }
  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
    if (!opcodeSupportsMemoryAddressSpace(Op.Opcode))
      return false;
    if (Op.Opcode == NdOp::INTRINSIC) {
      if (Op.NumInputs == 0 || !Op.Inputs[0].isConst())
        return false;
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
      // These instructions import/export the full extended state. The scalar
      // emulator cannot authenticate unknown SIMD registers or target XSTATE
      // feature configuration, so every mode stops before retaining stale x87.
      if (x87ContextSynchronizesExternalState(Id))
        return false;
      if (!intrinsicSupportsMemoryAddressSpace(Id) ||
          !intrinsicMemoryAddressSpaceShapeIsValid(
              Id, Op.NumInputs, Op.Output.Size,
              Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
              Op.NumInputs > 2 ? Op.Inputs[2].Size : 0,
              Op.NumInputs > 3 ? Op.Inputs[3].Size : 0))
        return false;
      switch (Id) {
      case Intrinsic::X86FPMaskCompareMemoryState:
      case Intrinsic::X86FPComiMemoryState:
      case Intrinsic::X86FPRoundMemoryState:
      case Intrinsic::X86FPScalarConvertMemoryState:
      case Intrinsic::X86F16CReadState:
      case Intrinsic::X86F16CStoreState:
      case Intrinsic::X86FPPackedConvertMemoryState:
      case Intrinsic::X86FPApprox12MemoryState:
      case Intrinsic::X86FPArithMemoryState:
        return executeX86ScalarFPState(Op);
      case Intrinsic::MaskedLoadB:
      case Intrinsic::MaskedLoadW:
      case Intrinsic::MaskedLoadD:
      case Intrinsic::MaskedLoadQ:
      case Intrinsic::MaskedStoreW:
      case Intrinsic::MaskedStoreD:
      case Intrinsic::MaskedStoreQ:
      case Intrinsic::MaskedStoreB:
      case Intrinsic::Clflush:
      case Intrinsic::Clflushopt:
      case Intrinsic::Clwb:
      case Intrinsic::Prefetch:
      case Intrinsic::PrefetchT0:
      case Intrinsic::PrefetchT1:
      case Intrinsic::PrefetchT2:
      case Intrinsic::PrefetchNta:
      case Intrinsic::PrefetchW:
      case Intrinsic::PrefetchWT1:
      case Intrinsic::Ldmxcsr:
      case Intrinsic::Stmxcsr:
      case Intrinsic::AMXLoadConfig:
      case Intrinsic::AMXStoreConfig:
      case Intrinsic::AMXTileLoad:
      case Intrinsic::AMXTileStore:
      case Intrinsic::X86FourFMA:
      case Intrinsic::X86VP4DPWSSD:
      case Intrinsic::X86VP4DPWSSDS:
      case Intrinsic::RequireAligned:
      case Intrinsic::X86LegacyRaoAdd:
      case Intrinsic::X86LegacyRaoAnd:
      case Intrinsic::X86LegacyRaoOr:
      case Intrinsic::X86LegacyRaoXor:
      case Intrinsic::X86LegacyCmpccXadd:
      case Intrinsic::ApxRaoAdd:
      case Intrinsic::ApxRaoAnd:
      case Intrinsic::ApxRaoOr:
      case Intrinsic::ApxRaoXor:
      case Intrinsic::ApxCmpccXadd:
        return executeIntrinsic(Op);
      default:
        // Segmented strings still require architectural REP/DF/flags state
        // that this constant-tracing engine does not model.  Stop rather than
        // approximate an observable memory effect.
        return false;
      }
    }
  }
  switch (Op.Opcode) {
  case NdOp::BRANCH:
  case NdOp::COND_BR:
  case NdOp::RETURN:
    // These change or end control flow: the single linear execution path the
    // emulator models stops here.
    return false;

  case NdOp::INDIR_BR:
    ReachedIndirectBranchTarget.reset();
    ReachedSourceMode.reset();
    ReachedTargetMode.reset();
    if (Op.NumInputs >= 1)
      ReachedIndirectBranchTarget = Op.Inputs[0];
    return false;

  case NdOp::CALL:
  case NdOp::INDIR_CALL:
    // A call returns to the following instruction, so it does not end the
    // linear path the way a branch does.  When the caller has declared the
    // call-preserved registers, drop the values of every other (caller-saved)
    // register and continue, so a table base materialised *after* an
    // intervening call (a `bl`/`call` inside a switch block before the base
    // `lea`/`adr`) is still folded, without ever reading a stale caller-saved
    // value across the call.  Table/target soundness is still enforced by the
    // segment and validity checks at every use site.  Absent an ABI, fall back
    // to the conservative model: a call ends the emulated path.
    if (!StepOverCalls)
      return false;
    clobberVolatileRegisters();
    forgetRISCVMISA();
    RISCVFCSR.reset();
    PowerPCVSCRSat.reset();
    return true;

  case NdOp::INTRINSIC:
    if (Op.NumInputs >= 1 && Op.Inputs[0].isConst()) {
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
      if (const auto CPA = aarch64CPAOperation(Id)) {
        if (Img.Arch != Arch::AArch64 || !lowAArch64CPAShapeIsValid(Op))
          return false;
        if (llvm::all_of(llvm::ArrayRef(Op.Inputs).slice(1, CPA->Sources),
                         [&](const NdVar &Input) {
                           return knownOperandBytes(Input, 0, Input.Size);
                         })) {
          const auto Result = scalarCPAResult(
              *CPA, readOperand(Op.Inputs[1]), readOperand(Op.Inputs[2]),
              CPA->Sources == 3 ? readOperand(Op.Inputs[3]) : 0, CPAChecks);
          if (Result) {
            writeOutput(Op.Output, *Result);
            return true;
          }
        }
        if (CPAChecks)
          return false;
        // Without a proven value, preserve the ordinary strict/lenient
        // handling of an unknown intrinsic output below.
      }
      if (integer_memory::owns(Id))
        return executeIntegerMemory(Op, Id);
      // The explicit portable x87 profile cannot silently skip an unmodeled
      // state boundary, even when the surrounding scalar tracer is lenient.
      if (X87PortableMode && x87ContextSynchronizesExternalState(Id))
        return false;
      if (isX86FPStateIntrinsic(Id))
        return executeX86ScalarFPState(Op);
      if (Id == Intrinsic::CetRdSsp || Id == Intrinsic::CetIncSsp ||
          Id == Intrinsic::CetRstorssp || Id == Intrinsic::CetSaveprevssp ||
          Id == Intrinsic::CetSetssbsy || Id == Intrinsic::CetClrssbsy)
        return executeIntrinsic(Op);
      if (isX87ContextIntrinsic(Id))
        return executeX87Context(Op);
      // Guarded native values have no complete concrete stack/status model.
      // Lenient tracing must not skip their operations or runtime guards.
      if (isX87GuardedValueIntrinsic(Id))
        return false;
      // These value helpers require native x87. Skipping one would retain a
      // stale status word for its following synthetic read, even if the
      // tracer invalidated the numeric output.
#define NEVERD_X87_VALUE_HELPER(ID, Name, Asm, Operands, PopsST1,              \
                                SamplesStatus)                                 \
  if (Id == Intrinsic::ID)                                                     \
    return false;
#include "neverd/ir/intrinsics/X86/X87ValueInstructions.def"
      if (Id == Intrinsic::X87Fprem || Id == Intrinsic::X87Fprem1 ||
          Id == Intrinsic::X87ReadStatus || Id == Intrinsic::X87Fninit ||
          Id == Intrinsic::X87Fnclex || Id == Intrinsic::X87Wait ||
          x87StackEffect(Id) || isX87ConstantControlIntrinsic(Id))
        return executeX87(Op);
      if (Id == Intrinsic::MaskedLoadB || Id == Intrinsic::MaskedLoadW ||
          Id == Intrinsic::MaskedLoadD || Id == Intrinsic::MaskedLoadQ ||
          Id == Intrinsic::MaskedStoreW || Id == Intrinsic::MaskedStoreD ||
          Id == Intrinsic::MaskedStoreQ || Id == Intrinsic::MaskedStoreB ||
          Id == Intrinsic::Clflush || Id == Intrinsic::Clflushopt ||
          Id == Intrinsic::Clwb || Id == Intrinsic::Prefetch ||
          Id == Intrinsic::PrefetchT0 || Id == Intrinsic::PrefetchT1 ||
          Id == Intrinsic::PrefetchT2 || Id == Intrinsic::PrefetchNta ||
          Id == Intrinsic::PrefetchW || Id == Intrinsic::PrefetchWT1 ||
          Id == Intrinsic::Ldmxcsr || Id == Intrinsic::Stmxcsr ||
          Id == Intrinsic::X86RequireDivPrecondition ||
          Id == Intrinsic::RequireAligned || Id == Intrinsic::AMXLoadConfig ||
          Id == Intrinsic::AMXStoreConfig || Id == Intrinsic::AMXTileLoad ||
          Id == Intrinsic::AMXTileStore || Id == Intrinsic::AMXTileZero ||
          Id == Intrinsic::AMXClearStartRow ||
          Id == Intrinsic::AMXTileCompute || Id == Intrinsic::AMXTileRow ||
          Id == Intrinsic::X86AMXState || Id == Intrinsic::Pdep ||
          Id == Intrinsic::Pext || Id == Intrinsic::Mpsadbw ||
          Id == Intrinsic::Vdbpsadbw || Id == Intrinsic::X86FourFMA ||
          Id == Intrinsic::F16CConvert || Id == Intrinsic::X86VP4DPWSSD ||
          Id == Intrinsic::X86VP4DPWSSDS || Id == Intrinsic::X86ApproxFloat ||
          Id == Intrinsic::X86FPClass || Id == Intrinsic::X86FPArith ||
          Id == Intrinsic::X86FPConvert ||
          Id == Intrinsic::X86FPRoundTransform ||
          Id == Intrinsic::X86FPExtract || Id == Intrinsic::X86FPRange ||
          Id == Intrinsic::X86FPFixup || Id == Intrinsic::X86FPScale ||
          Id == Intrinsic::X86FPCompare || Id == Intrinsic::EVEXCompressStore ||
          Id == Intrinsic::EVEXExpandLoad || Id == Intrinsic::AesEnc ||
          Id == Intrinsic::AesEncLast || Id == Intrinsic::AesDec ||
          Id == Intrinsic::AesDecLast || Id == Intrinsic::Pclmulqdq ||
          isX86AtomicIntrinsic(Id) || Id == Intrinsic::RISCVFloating ||
          Id == Intrinsic::RISCVFPControl)
        return executeIntrinsic(Op);
    }
    // Opaque intrinsic (SSE/NEON vector op, etc.): it cannot alter control
    // flow, so linear constant-tracing must continue past it.  Its result is
    // unknown — invalidate the output register so dependents do not fold a
    // stale value; registers it does not write (e.g. a loop-invariant table
    // base in a GP register materialised by a later `lea`) are preserved.
    if (StrictMode)
      return false;
    forgetReservations();
    ++Skips.ApproximatedOps;
    if (Op.Output.isReg() || Op.Output.isTemp()) {
      Registers.erase(Op.Output.Offset);
      WideRegisters.erase(Op.Output.Offset);
      UnknownBits.erase(Op.Output.Offset);
    }
    // A skipped full-state import or export leaves no x87 context to trust.
    if (Op.NumInputs >= 1 && Op.Inputs[0].isConst() &&
        x87ContextSynchronizesExternalState(
            static_cast<Intrinsic>(Op.Inputs[0].Offset))) {
      X87ContextKnown = false;
      X87PayloadKnown = 0;
    }
    return !StrictMode;

#include "NdOpEmulatorScalarCases.inc"

  case NdOp::LOAD:
    return executeLoad(Op);

  case NdOp::FLOAT_ADD:
  case NdOp::FLOAT_SUB:
  case NdOp::FLOAT_MULT:
  case NdOp::FLOAT_DIV:
  case NdOp::FLOAT_FMA:
  case NdOp::FLOAT_NEG:
  case NdOp::FLOAT_ABS:
  case NdOp::FLOAT_SQRT:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
  case NdOp::FLOAT_ISNAN:
    return executeFloatArith(Op);

  case NdOp::FLOAT_INT2FLOAT:
  case NdOp::FLOAT_UINT2FLOAT:
  case NdOp::FLOAT_FLOAT2INT:
  case NdOp::FLOAT_FLOAT2UINT:
  case NdOp::FLOAT_FLOAT2FLOAT:
  case NdOp::FLOAT_ROUNDEVEN:
    return executeFloatConvert(Op);

  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
    return executeCompare(Op);

  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::BOOL_NOT:
    return executeBool(Op);

  case NdOp::SELECT:
  case NdOp::INT_NOT:
  case NdOp::POPCOUNT:
  case NdOp::LZCOUNT:
  case NdOp::INSERT:
  case NdOp::EXTRACT:
    return executeMisc(Op);

  case NdOp::STORE:
    return executeStore(Op);

  case NdOp::ATOMIC_XCHG: {
    const LowMemoryOperandView Memory = lowMemoryOperands(Op);
    if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64) || !Memory.Complete ||
        Memory.AccessSize > sizeof(uint64_t)) {
      ++Skips.UnsupportedOps;
      if (Op.Output.isReg() || Op.Output.isTemp()) {
        Registers.erase(Op.Output.Offset);
        WideRegisters.erase(Op.Output.Offset);
        UnknownBits.erase(Op.Output.Offset);
      }
      return false;
    }
    const auto Address = resolveMemoryAddress(Op, readOperand(*Memory.Address));
    if (!Address || !canWriteMemoryBytes(*Address, Memory.AccessSize))
      return false;
    const auto Old = loadMemory(*Address, Memory.AccessSize);
    if (!Old || !storeMemory(*Address, Memory.AccessSize,
                             readOperand(*Memory.StoredValue)))
      return false;
    // The address and source may share the output register. Commit its old
    // value only after the complete memory transaction succeeds.
    writeOutput(Op.Output, *Old);
    return true;
  }

  case NdOp::ATOMIC_ADD: {
    const LowMemoryOperandView Memory = lowMemoryOperands(Op);
    if (!Memory.Complete || Memory.AccessSize > 8)
      return false;
    auto Addr = resolveMemoryAddress(Op, readOperand(*Memory.Address));
    if (!Addr)
      return false;
    auto Old = loadMemory(*Addr, Memory.AccessSize);
    if (!Old)
      return false;
    if (!storeMemory(*Addr, Memory.AccessSize,
                     *Old + readOperand(*Memory.StoredValue)))
      return false;
    writeOutput(Op.Output, *Old);
    return true;
  }

  case NdOp::ATOMIC_CMPXCHG: {
    const LowMemoryOperandView Memory = lowMemoryOperands(Op);
    if (!Memory.Complete)
      return false;
    auto Addr = resolveMemoryAddress(Op, readOperand(*Memory.Address));
    if (!Addr || !canWriteMemoryBytes(*Addr, Memory.AccessSize))
      return false;
    if (Memory.AccessSize == 16) {
      const auto Old = loadMemoryBytes(*Addr, 16);
      const std::vector<uint8_t> Expected =
          readOperandBytes(*Memory.ExpectedValue);
      const std::vector<uint8_t> Desired =
          readOperandBytes(*Memory.StoredValue);
      if (!Old || Expected.size() != 16 || Desired.size() != 16)
        return false;
      if (*Old == Expected && !storeMemoryBytes(*Addr, Desired))
        return false;
      writeOutputBytes(Op.Output, *Old);
      return true;
    }
    if (Memory.AccessSize > 8) {
      ++Skips.UnsupportedOps;
      return false;
    }
    auto Old = loadMemory(*Addr, Memory.AccessSize);
    if (!Old)
      return false;
    uint64_t Mask =
        Memory.AccessSize < 8 ? (1ULL << (Memory.AccessSize * 8)) - 1 : ~0ULL;
    if (*Old == (readOperand(*Memory.ExpectedValue) & Mask) &&
        !storeMemory(*Addr, Memory.AccessSize,
                     readOperand(*Memory.StoredValue) & Mask))
      return false;
    writeOutput(Op.Output, *Old);
    return true;
  }

  case NdOp::NOP:
    return true;

  default:
    // An opcode with no model here — floating point, a cast the lifters route
    // through no other operation.  The path continues by default because a
    // switch dispatch is recovered from a constant that every use site
    // re-validates against the image, so carrying on past what does not feed
    // the address costs nothing and stopping loses tables.  Counted either
    // way, so a caller can tell a folded constant from one that stepped over
    // something on its way here.
    ++Skips.UnsupportedOps;
    if (!StrictMode) {
      forgetReservations();
    }
    return !StrictMode;
  }
}

size_t NdOpEmulator::run(const std::vector<LowOp> &Ops) {
  return runImpl(Ops, {});
}

size_t NdOpEmulator::run(const LowBlock &Block) {
  if (!Block.InstructionBoundaries.empty()) {
    if (llvm::Error Error = validateLowInstructionBoundaries(
            Block, LowInstructionBoundaryRequirement::Required)) {
      llvm::consumeError(std::move(Error));
      return 0;
    }
  }
  return runImpl(Block.Ops, Block.InstructionBoundaries);
}

size_t
NdOpEmulator::runImpl(llvm::ArrayRef<LowOp> Ops,
                      llvm::ArrayRef<LowInstructionBoundary> Boundaries) {
  size_t Count = 0;
  for (size_t I = 0; I < Ops.size();) {
    const LowOp &Op = Ops[I];
    if (const size_t End = predicatedInstructionEnd(Ops, Boundaries, I)) {
      if (Op.NumInputs < 2)
        break;
      const NdVar &Predicate = Op.Inputs[1];
      std::optional<uint64_t> PredicateValue;
      if (Predicate.isConst())
        PredicateValue = Predicate.Offset;
      else if (Predicate.isReg() || Predicate.isTemp())
        PredicateValue = getRegister(Predicate.Offset);
      if (!PredicateValue)
        break;
      // The guard targets the next instruction when !predicate holds. A
      // concrete true guard therefore skips every remaining effect in this
      // instruction; a false guard executes them in order.  Neither choice is
      // a block terminator by itself.
      if (*PredicateValue != 0) {
        I = End;
        continue;
      }
      ++I;
      continue;
    }
    if (!stepImpl(Op, Ops.drop_front(I + 1))) {
      if (Op.Opcode == NdOp::INDIR_BR) {
        if (const LowInstructionBoundary *Boundary =
                boundaryForOp(Ops, Boundaries, I)) {
          ReachedSourceMode = Boundary->Mode;
          ReachedTargetMode = Boundary->TargetMode;
        }
      }
      break;
    }
    ++Count;
    ++I;
  }
  return Count;
}

std::optional<uint64_t> NdOpEmulator::reachedIndirectTarget() const {
  if (!ReachedIndirectBranchTarget)
    return std::nullopt;
  if (ReachedIndirectBranchTarget->isConst())
    return ReachedIndirectBranchTarget->Offset;
  if (ReachedIndirectBranchTarget->isReg() ||
      ReachedIndirectBranchTarget->isTemp())
    return getRegister(ReachedIndirectBranchTarget->Offset);
  return std::nullopt;
}

std::optional<uint64_t>
NdOpEmulator::computeTarget(const std::vector<LowOp> &Ops, uint64_t IndexRegOff,
                            uint64_t IndexValue) {
  reset();
  setRegister(IndexRegOff, IndexValue);
  run(Ops);
  return reachedIndirectTarget();
}

std::optional<LowControlTarget>
NdOpEmulator::computeTarget(const LowBlock &Block, uint64_t IndexRegOff,
                            uint64_t IndexValue) {
  reset();
  setRegister(IndexRegOff, IndexValue);
  run(Block);

  const std::optional<uint64_t> RawTarget = reachedIndirectTarget();
  if (!RawTarget || !ReachedSourceMode || !ReachedTargetMode)
    return std::nullopt;
  llvm::Expected<LowControlTarget> Target = canonicalizeImageControlTarget(
      Img, *ReachedSourceMode, *ReachedTargetMode, *RawTarget);
  if (!Target) {
    llvm::consumeError(Target.takeError());
    return std::nullopt;
  }
  return *Target;
}

void NdOpEmulator::collapseLoadRecords(std::vector<LoadRecord> &Records) {
  if (Records.size() <= 1)
    return;

  std::sort(
      Records.begin(), Records.end(),
      [](const LoadRecord &A, const LoadRecord &B) { return A.Addr < B.Addr; });

  std::vector<LoadRecord> Collapsed;
  Collapsed.push_back(Records[0]);
  uint16_t UnitSize = Records[0].Size;
  for (size_t I = 1; I < Records.size(); ++I) {
    auto &Last = Collapsed.back();
    uint64_t LastEnd = Last.Addr + Last.Size;
    if (Records[I].Addr <= LastEnd && Records[I].Size == UnitSize) {
      uint64_t NewEnd = Records[I].Addr + Records[I].Size;
      if (NewEnd > LastEnd)
        Last.Size = static_cast<uint16_t>(NewEnd - Last.Addr);
    } else {
      Collapsed.push_back(Records[I]);
      UnitSize = Records[I].Size;
    }
  }
  Records = std::move(Collapsed);
}

template <size_t Extent>
void NdOpEmulator::writeFullWidthOutput(
    const NdVar &Output, std::span<const uint8_t, Extent> Value) {
  static_assert(Extent != std::dynamic_extent && Extent > sizeof(uint64_t));
  assert(Output.Size == Extent);
  if (Output.isReg() && UnknownBits.empty()) {
    auto Existing = WideRegisters.find(Output.Offset);
    if (Existing != WideRegisters.end() && Existing->second.size() >= Extent) {
      Registers[Output.Offset] =
          updateWideRegisterView(Existing->second, Value, Extent);
      return;
    }
  }
  writeOutputBytes(Output, llvm::ArrayRef(Value.data(), Value.size()));
}

template void
NdOpEmulator::writeFullWidthOutput(const NdVar &,
                                   std::span<const uint8_t, ppc::VectorBytes>);

} // namespace neverd
