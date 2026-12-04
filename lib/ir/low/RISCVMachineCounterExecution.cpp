//===- RISCVMachineCounterExecution.cpp - Machine counter accesses --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/intrinsics/RISCV/RISCVCSR.h"
#include "neverd/ir/low/NdOpEmulator.h"

#include <cstdint>
#include <limits>
#include <utility>

using namespace neverd;

NdOpEmulator::MachineCSRReader &NdOpEmulator::counterCSRReader() {
  if (auto *MISA = RISCVMachineCSRReader.target<ConfiguredMISA>())
    return MISA->Fallback;
  return RISCVMachineCSRReader;
}

void NdOpEmulator::replaceMachineCSRReader(MachineCSRReader Read,
                                           MachineCSRAccess Access) {
  forgetRISCVMISA();
  CSRAccess = Access;
  if (auto *Counters = RISCVMachineCSRReader.target<WritableCounters>())
    Counters->Read = std::move(Read);
  else
    RISCVMachineCSRReader = std::move(Read);
}

void NdOpEmulator::setRISCVMachineCounterUpdater(MachineCounterUpdater Update) {
  auto &Reader = counterCSRReader();
  if (auto *Counters = Reader.target<WritableCounters>()) {
    if (Update) {
      Counters->Update = std::move(Update);
    } else {
      auto Prior = std::move(Counters->Read);
      Reader.swap(Prior);
    }
  } else if (Update) {
    MachineCSRReader Next = WritableCounters{{}, std::move(Update)};
    Next.target<WritableCounters>()->Read.swap(Reader);
    Reader.swap(Next);
  }
}

bool NdOpEmulator::executeMachineCounterUpdate(const LowOp &Op, Intrinsic Id) {
  const unsigned XLen = Img.getPointerSize();
  const bool ReadOld = Id != Intrinsic::RISCVWriteMachineCounter;
  auto *Counters = counterCSRReader().target<WritableCounters>();
  if (!Counters || Op.NumInputs != 3 || Op.Inputs[0].Offset != unsigned(Id) ||
      Op.Inputs[0].Size != sizeof(Intrinsic) ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      (ReadOld ? ((!Op.Output.isReg() && !Op.Output.isTemp()) ||
                  Op.Output.Size != XLen)
               : Op.Output.Size != 0))
    return false;
  const auto &Source = Op.Inputs[1];
  const auto &Selector = Op.Inputs[2];
  if (!Selector.isConst() || Selector.Size != sizeof(uint16_t) ||
      (!Source.isReg() && !Source.isTemp() && !Source.isConst()) ||
      Source.Size != XLen || !knownOperandBytes(Source, 0, XLen))
    return false;
  const auto *Counter = riscv::machineCounter(Selector.Offset, Img.Arch);
  if (!Counter)
    return false;

  const uint64_t Field = XLen == sizeof(uint32_t) ? UINT32_MAX : UINT64_MAX;
  const uint64_t Operand = readOperand(Source) & Field;
  const bool Modify = Id == Intrinsic::RISCVSetMachineCounter ||
                      Id == Intrinsic::RISCVClearMachineCounter;
  const unsigned Shift =
      Counter->HighHalf ? std::numeric_limits<uint32_t>::digits : 0;
  const uint64_t Mask = (Modify ? Operand : Field) << Shift;
  const uint64_t Bits =
      Id == Intrinsic::RISCVClearMachineCounter ? 0 : Operand << Shift;
  const auto Old = Counters->Update({Counter->Kind, Mask, Bits, ReadOld});
  if (!Old)
    return false;
  if (ReadOld)
    writeOutput(Op.Output, (*Old >> Shift) & Field);
  return true;
}
