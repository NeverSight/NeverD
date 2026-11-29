//===- X86InterruptRouter.cpp - x86 IPI and device delivery ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Route x2APIC IPIs and device signals into the CPU's existing event banks.
//===----------------------------------------------------------------------===//

#include "neverd/analysis/arch/x86_64/X86InterruptRouter.h"

#include "llvm/Support/Errc.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace neverd::analysis {
namespace {

using Delivery = X86InterruptRouter::Delivery;
enum class Shorthand : unsigned { Destination, Self, All, Other };

llvm::Error unsupported(const char *Reason) {
  return llvm::createStringError(llvm::errc::not_supported, Reason);
}

bool matches(uint32_t ID, uint32_t Sender, uint32_t Destination, bool Logical,
             Shorthand Select) {
  switch (Select) {
  case Shorthand::Self:
    return ID == Sender;
  case Shorthand::Other:
    return ID != Sender;
  case Shorthand::All:
    return true;
  case Shorthand::Destination:
    if (Destination == UINT32_MAX)
      return true;
    if (!Logical)
      return ID == Destination;
    // The x2APIC logical ID has a 16-bit cluster and one of 16 member bits.
    return ((ID >> 4) & 0xffff) == (Destination >> 16) &&
           (Destination & (1u << (ID & 15)));
  }
  llvm_unreachable("invalid IPI shorthand");
}

void latchSystemInput(X86ModeInterrupts &Bank, Delivery Mode, uint8_t Vector,
                      bool Asserted) {
  switch (Mode) {
  case Delivery::NMI:
    Bank.NMIPending = true;
    break;
  case Delivery::SMI:
    Bank.SMIPending = true;
    break;
  case Delivery::INIT:
    if (Asserted) {
      Bank.INITPending = true;
      Bank.StartupVector.reset();
    }
    break;
  case Delivery::SIPI:
    Bank.StartupVector = Vector;
    break;
  default:
    llvm_unreachable("fixed interrupts use the local APIC");
  }
}

} // namespace

llvm::Error X86InterruptRouter::addProcessor(uint32_t ID,
                                             X86ModeInterrupts Initial) {
  if (ID == UINT32_MAX ||
      !CPUs.emplace(ID, Processor{std::move(Initial)}).second)
    return llvm::createStringError(llvm::errc::invalid_argument,
                                   "invalid or duplicate x2APIC ID");
  return llvm::Error::success();
}

llvm::Expected<X86ModeInterrupts &> X86InterruptRouter::inputs(uint32_t ID) {
  auto I = CPUs.find(ID);
  if (I == CPUs.end())
    return llvm::createStringError(llvm::errc::invalid_argument,
                                   "unknown x2APIC destination");
  return I->second.Inputs;
}

llvm::Expected<uint64_t> X86InterruptRouter::readICR(uint32_t Sender) const {
  auto I = CPUs.find(Sender);
  if (I == CPUs.end())
    return llvm::createStringError(llvm::errc::invalid_argument,
                                   "unknown x2APIC sender");
  return I->second.ICR;
}

llvm::Expected<std::optional<uint64_t>>
X86InterruptRouter::readMSR(uint32_t CPU, uint32_t Index) const {
  auto I = CPUs.find(CPU);
  if (I == CPUs.end())
    return unsupported("unknown x2APIC processor");
  const auto &APIC = I->second.Inputs.APIC;
  const auto &State = APIC.state();
  switch (Index) {
  case IDMsr:
    return CPU;
  case TPRMsr:
    return State.TPR;
  case PPRMsr:
    return APIC.processorPriority();
  case LDRMsr:
    return uint32_t((CPU >> 4) << 16) | (1u << (CPU & 15));
  case ICRMsr:
    return I->second.ICR;
  }
  if (Index >= 0x810 && Index <= 0x827) {
    const auto &Bits = Index < 0x818   ? State.ISR
                       : Index < 0x820 ? State.TMR
                                       : State.IRR;
    return Bits[Index & 7];
  }
  return std::optional<uint64_t>{};
}

llvm::Error
X86InterruptRouter::deliverLowest(llvm::ArrayRef<uint32_t> Candidates,
                                  uint8_t Vector, bool Level, bool Asserted) {
  if (Candidates.empty() || (Level && !Asserted))
    return llvm::Error::success();
  if (Candidates.size() > 1 && !TaskPriorityArbitration)
    return unsupported(
        "multiple lowest-priority recipients require chipset arbitration");
  unsigned Best = 256;
  std::vector<uint32_t> Tied;
  for (uint32_t ID : Candidates) {
    const unsigned Priority = CPUs.at(ID).Inputs.APIC.state().TPR >> 4;
    if (Priority < Best) {
      Best = Priority;
      Tied.clear();
    }
    if (Priority == Best)
      Tied.push_back(ID);
  }
  const auto Next =
      LastLowest ? std::upper_bound(Tied.begin(), Tied.end(), *LastLowest)
                 : Tied.begin();
  LastLowest = Next == Tied.end() ? Tied.front() : *Next;
  (void)CPUs.at(*LastLowest)
      .Inputs.APIC.receiveFixedInterrupt(Vector, Level, Asserted);
  return llvm::Error::success();
}

llvm::Error X86InterruptRouter::writeICR(uint32_t Sender, uint64_t Command) {
  auto Source = CPUs.find(Sender);
  if (Source == CPUs.end())
    return llvm::createStringError(llvm::errc::invalid_argument,
                                   "unknown x2APIC sender");
  constexpr uint32_t Admitted = 0xc0000 | 0xc000 | 0x800 | 0x700 | 0xff;
  if (uint32_t(Command) & ~Admitted)
    return unsupported("IPI contains unbound reserved or delivery-status bits");
  const auto Mode = Delivery((Command >> 8) & 7);
  const auto Vector = uint8_t(Command);
  if (Mode != Delivery::Fixed && Mode != Delivery::Lowest &&
      Mode != Delivery::SMI && Mode != Delivery::NMI &&
      Mode != Delivery::INIT && Mode != Delivery::SIPI)
    return unsupported(
        "IPI requires a delivery mode outside this x2APIC binding");
  if ((Mode == Delivery::Fixed || Mode == Delivery::Lowest) && Vector < 16)
    return unsupported("illegal fixed vector requires an APIC error bank");
  const bool Level = Command & (1u << 15), Asserted = Command & (1u << 14);
  const auto Select = Shorthand((Command >> 18) & 3);
  std::vector<uint32_t> Candidates;
  for (auto &[ID, CPU] : CPUs) {
    if (!matches(ID, Sender, Command >> 32, Command & 0x800, Select))
      continue;
    auto &Bank = CPU.Inputs;
    switch (Mode) {
    case Delivery::Lowest:
      Candidates.push_back(ID);
      break;
    case Delivery::Fixed:
      (void)Bank.APIC.receiveFixedInterrupt(Vector, Level, Asserted);
      break;
    case Delivery::NMI:
    case Delivery::SMI:
    case Delivery::INIT:
    case Delivery::SIPI:
      latchSystemInput(Bank, Mode, Vector, !Level || Asserted);
      break;
    }
  }
  if (Mode == Delivery::Lowest)
    if (auto E = deliverLowest(Candidates, Vector, Level, Asserted))
      return E;
  Source->second.ICR = Command;
  return llvm::Error::success();
}

llvm::Expected<bool>
X86InterruptRouter::writeMSR(uint32_t Sender, uint32_t Index, uint64_t Value) {
  switch (Index) {
  case TPRMsr: {
    if (Value > UINT8_MAX)
      return false;
    auto Bank = inputs(Sender);
    if (!Bank)
      return Bank.takeError();
    Bank->APIC.setTaskPriority(uint8_t(Value));
    return true;
  }
  case ICRMsr:
    if (auto E = writeICR(Sender, Value))
      return std::move(E);
    return true;
  case EOIMsr: {
    if (Value)
      return false;
    auto Result = endOfInterrupt(Sender);
    if (!Result)
      return Result.takeError();
    return true;
  }
  case SelfIPIMsr: {
    if (Value > UINT8_MAX)
      return false;
    if (Value < 16)
      return unsupported("illegal self IPI vector requires an APIC error bank");
    auto Bank = inputs(Sender);
    if (!Bank)
      return Bank.takeError();
    (void)Bank->APIC.receiveFixedInterrupt(uint8_t(Value), false, true);
    return true;
  }
  default:
    return false;
  }
}

llvm::Error X86InterruptRouter::writeMSI(uint64_t Address, uint32_t Data) {
  if ((Address & ~uint64_t{0xff008}) != 0xfee00000 || (Data & ~0xc7ffu))
    return unsupported(
        "device message requires an unbound MSI format or delivery mode");
  const auto Destination = uint8_t(Address >> 12);
  if (Destination == 0xff)
    return unsupported(
        "compatibility MSI broadcast requires a platform binding");
  const auto Mode = Delivery((Data >> 8) & 7);
  const bool Level = Data & 0x8000, Asserted = Data & 0x4000;
  if (Mode != Delivery::Fixed && Mode != Delivery::Lowest &&
      Mode != Delivery::NMI && Mode != Delivery::SMI)
    return unsupported(
        "device delivery mode requires an external interrupt producer");
  if ((Mode == Delivery::Fixed || Mode == Delivery::Lowest) &&
      uint8_t(Data) < 16)
    return unsupported("illegal MSI vector requires an APIC error bank");
  if ((Mode == Delivery::NMI || Mode == Delivery::SMI) && Level)
    return unsupported(
        "platform has not bound a level-triggered nonmaskable MSI");
  if (auto I = CPUs.find(Destination); I != CPUs.end()) {
    auto &Bank = I->second.Inputs;
    if (Mode == Delivery::NMI || Mode == Delivery::SMI)
      latchSystemInput(Bank, Mode, 0, true);
    else
      (void)Bank.APIC.receiveFixedInterrupt(uint8_t(Data), Level, Asserted);
  }
  return llvm::Error::success();
}

llvm::Error X86InterruptRouter::deliverRemappedMSI(uint32_t Destination,
                                                   bool Logical,
                                                   bool LowestPriority,
                                                   uint8_t Vector) {
  if (Vector < 16)
    return unsupported("illegal remapped vector requires an APIC error bank");
  std::vector<uint32_t> Candidates;
  for (auto &[ID, CPU] : CPUs) {
    if (!matches(ID, 0, Destination, Logical, Shorthand::Destination))
      continue;
    if (LowestPriority)
      Candidates.push_back(ID);
    else
      (void)CPU.Inputs.APIC.receiveFixedInterrupt(Vector, false, true);
  }
  return LowestPriority ? deliverLowest(Candidates, Vector, false, true)
                        : llvm::Error::success();
}

llvm::Error X86InterruptRouter::bindPin(unsigned Number, uint8_t Destination,
                                        uint8_t Vector, bool Level,
                                        bool Masked) {
  if (Destination == 0xff)
    return unsupported(
        "fixed I/O APIC pin requires a bound physical target and vector");
  return bindPin(Number,
                 {Destination, Vector, Delivery::Fixed, false, Level, Masked});
}

llvm::Error X86InterruptRouter::bindPin(unsigned Number, Redirection Route) {
  const bool Group = Route.Logical || Route.Destination == UINT32_MAX;
  if (!Group && !CPUs.contains(Route.Destination))
    return unsupported("I/O APIC pin requires a bound physical destination");
  switch (Route.Mode) {
  case Delivery::Lowest:
    if (Group && !TaskPriorityArbitration)
      return unsupported(
          "lowest-priority group pin requires chipset arbitration");
    [[fallthrough]];
  case Delivery::Fixed:
    if (Route.Vector < 16)
      return unsupported("illegal I/O APIC vector requires an APIC error bank");
    break;
  case Delivery::SMI:
  case Delivery::NMI:
  case Delivery::INIT:
    if (Route.Level)
      return unsupported(
          "system I/O APIC pins require edge-triggered delivery");
    break;
  default:
    return unsupported("unbound I/O APIC delivery mode");
  }
  if (!Pins.emplace(Number, Pin{Route}).second)
    return llvm::createStringError(llvm::errc::invalid_argument,
                                   "I/O APIC pin already bound");
  return llvm::Error::success();
}

void X86InterruptRouter::servicePin(Pin &P) {
  const auto &R = P.Route;
  if (!P.Asserted || R.Masked || P.RemoteIRR)
    return;
  std::vector<uint32_t> Candidates;
  for (auto &[ID, CPU] : CPUs) {
    if (!matches(ID, 0, R.Destination, R.Logical, Shorthand::Destination))
      continue;
    if (R.Mode == Delivery::Lowest)
      Candidates.push_back(ID);
    else if (R.Mode == Delivery::Fixed) {
      (void)CPU.Inputs.APIC.receiveFixedInterrupt(R.Vector, R.Level, true);
      P.RemoteIRR = R.Level;
    } else
      latchSystemInput(CPU.Inputs, R.Mode, R.Vector, true);
  }
  if (!Candidates.empty()) {
    // bindPin resolves the arbitration policy before any line can be asserted.
    llvm::cantFail(deliverLowest(Candidates, R.Vector, R.Level, true));
    P.RemoteIRR = R.Level;
  }
}

llvm::Error X86InterruptRouter::setPinAsserted(unsigned Number, bool Asserted) {
  auto I = Pins.find(Number);
  if (I == Pins.end())
    return llvm::createStringError(llvm::errc::invalid_argument,
                                   "unknown I/O APIC pin");
  auto &P = I->second;
  if (P.Asserted != Asserted) {
    P.Asserted = Asserted;
    servicePin(P);
  }
  return llvm::Error::success();
}

llvm::Error X86InterruptRouter::setPinMasked(unsigned Number, bool Masked) {
  auto I = Pins.find(Number);
  if (I == Pins.end())
    return llvm::createStringError(llvm::errc::invalid_argument,
                                   "unknown I/O APIC pin");
  auto &P = I->second;
  P.Route.Masked = Masked;
  if (P.Route.Level)
    servicePin(P);
  return llvm::Error::success();
}

void X86InterruptRouter::ioApicEOI(uint8_t Vector) {
  for (auto &[Number, P] : Pins)
    if (P.Route.Vector == Vector && P.RemoteIRR) {
      P.RemoteIRR = false;
      servicePin(P);
    }
}

llvm::Expected<std::optional<translate::X86LocalApicEOI>>
X86InterruptRouter::endOfInterrupt(uint32_t CPU) {
  auto Bank = inputs(CPU);
  if (!Bank)
    return Bank.takeError();
  auto Result = Bank->APIC.endOfInterrupt();
  if (Result && Result->Broadcast)
    ioApicEOI(Result->Vector);
  return Result;
}

} // namespace neverd::analysis
