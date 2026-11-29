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

#include <utility>

namespace neverd::analysis {
namespace {

enum class Delivery : unsigned {
  Fixed = 0,
  SMI = 2,
  NMI = 4,
  INIT = 5,
  SIPI = 6
};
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
  if (Mode != Delivery::Fixed && Mode != Delivery::SMI &&
      Mode != Delivery::NMI && Mode != Delivery::INIT && Mode != Delivery::SIPI)
    return unsupported(
        "IPI requires a delivery mode outside this x2APIC binding");
  if (Mode == Delivery::Fixed && Vector < 16)
    return unsupported("illegal fixed vector requires an APIC error bank");
  const bool Level = Command & (1u << 15), Asserted = Command & (1u << 14);
  const auto Select = Shorthand((Command >> 18) & 3);
  for (auto &[ID, CPU] : CPUs) {
    if (!matches(ID, Sender, Command >> 32, Command & 0x800, Select))
      continue;
    auto &Bank = CPU.Inputs;
    switch (Mode) {
    case Delivery::Fixed:
      (void)Bank.APIC.receiveFixedInterrupt(Vector, Level, Asserted);
      break;
    case Delivery::NMI:
      Bank.NMIPending = true;
      break;
    case Delivery::SMI:
      Bank.SMIPending = true;
      break;
    case Delivery::INIT:
      if (!Level || Asserted) {
        Bank.INITPending = true;
        Bank.StartupVector.reset();
      }
      break;
    case Delivery::SIPI:
      Bank.StartupVector = Vector;
      break;
    }
  }
  Source->second.ICR = Command;
  return llvm::Error::success();
}

llvm::Expected<bool>
X86InterruptRouter::writeMSR(uint32_t Sender, uint32_t Index, uint64_t Value) {
  switch (Index) {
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
  // Compatibility-format MSI address FEEh, physical destination, RH clear.
  if ((Address & ~uint64_t{0xff000}) != 0xfee00000 || (Data & ~0x40ffu) ||
      uint8_t(Data) < 16)
    return unsupported(
        "device message requires an unbound MSI format or delivery mode");
  const auto Destination = uint8_t(Address >> 12);
  if (Destination == 0xff)
    return unsupported(
        "compatibility MSI broadcast requires a platform binding");
  if (auto I = CPUs.find(Destination); I != CPUs.end())
    (void)I->second.Inputs.APIC.receiveFixedInterrupt(uint8_t(Data), false,
                                                      true);
  return llvm::Error::success();
}

llvm::Error X86InterruptRouter::bindPin(unsigned Number, uint8_t Destination,
                                        uint8_t Vector, bool Level,
                                        bool Masked) {
  if (Vector < 16 || Destination == 0xff || !CPUs.contains(Destination))
    return unsupported(
        "fixed I/O APIC pin requires a bound physical target and vector");
  if (!Pins.emplace(Number, Pin{Destination, Vector, Level, Masked}).second)
    return llvm::createStringError(llvm::errc::invalid_argument,
                                   "I/O APIC pin already bound");
  return llvm::Error::success();
}

void X86InterruptRouter::servicePin(Pin &P) {
  if (!P.Asserted || P.Masked || P.RemoteIRR)
    return;
  (void)CPUs.at(P.Destination)
      .Inputs.APIC.receiveFixedInterrupt(P.Vector, P.Level, true);
  P.RemoteIRR = P.Level;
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
  P.Masked = Masked;
  if (P.Level)
    servicePin(P);
  return llvm::Error::success();
}

void X86InterruptRouter::ioApicEOI(uint8_t Vector) {
  for (auto &[Number, P] : Pins)
    if (P.Vector == Vector && P.RemoteIRR) {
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
