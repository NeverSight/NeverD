//===- LinuxKernelUART.cpp - Standalone serial driver lifetime ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The module owns struct uart_driver. The serial core publishes two opaque
/// pointers to a state array and a tty_driver while the driver is registered.
/// There are no ports, consoles, devices or calls into a host tty layer.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace llvm::support::endian;
namespace j = llvm::json;
constexpr uint64_t MinorLimit = 1 << 20;
} // namespace

llvm::Error KernelDrivers::UART::decode(const j::Object &O,
                                        const KernelDrivers &Drivers,
                                        unsigned Error) {
  auto Label = text(O, "driver_name", 512);
  if (!Label)
    return Label.takeError();
  Driver = std::move(*Label);
  auto Dev = text(O, "dev_name", 512);
  if (!Dev)
    return Dev.takeError();
  Device = std::move(*Dev);
  auto Get = [&](llvm::StringRef Name, uint32_t &Value,
                 uint64_t Limit) -> llvm::Error {
    auto N = number(O.get(Name), Name);
    if (!N)
      return N.takeError();
    if (*N >= Limit)
      return failure("invalid uart_driver " + Name);
    Value = static_cast<uint32_t>(*N);
    return llvm::Error::success();
  };
  if (auto E = Get("major", Major, 512))
    return E;
  if (auto E = Get("minor", Minor, MinorLimit))
    return E;
  if (auto E = Get("nr", Lines, MinorLimit + 1))
    return E;
  if (!Lines || Minor + Lines > MinorLimit)
    return failure("uart_driver requires a nonempty minor range");
  if (Error) {
    // Only an initial state allocation failure leaves the object unchanged.
    if (Error != 12 || O.get("state") || O.get("tty_driver"))
      return failure("failed uart_driver requires errno 12 and no handles");
    return llvm::Error::success();
  }
  auto Read = [&](llvm::StringRef Key, uint64_t &Value) -> llvm::Error {
    auto V = number(O.get(Key), Key);
    if (!V)
      return V.takeError();
    if (!*V)
      return failure("uart_driver requires a nonzero " + Key);
    Value = *V;
    return Drivers.checkHandle(Value, "uart_driver");
  };
  if (auto E = Read("state", State))
    return E;
  if (auto E = Read("tty_driver", TTY))
    return E;
  if (TTY == State)
    return failure("uart_driver requires distinct handles");
  return llvm::Error::success();
}

llvm::Error KernelDrivers::UART::bind(uint64_t Size, unsigned Width) const {
  const unsigned Standard = Width == 4 ? 36 : 64;
  if (Size != Standard && !(Width == 8 && Size == Standard + 8))
    return failure("unsupported uart_driver size");
  if (Width == 4 && (State >= 0xfffff001 || TTY >= 0xfffff001))
    return failure("invalid i386 uart_driver handle");
  return llvm::Error::success();
}

bool KernelDrivers::UART::overlaps(const UART &Other) const {
  return Driver == Other.Driver || Device == Other.Device ||
         (Major && Major == Other.Major && Minor < Other.Minor + Other.Lines &&
          Other.Minor < Minor + Lines);
}

llvm::Error KernelDrivers::UART::update(KernelServices &Services,
                                        ExecutionBackend &CPU, uint64_t Address,
                                        uint64_t Owner, bool Removing) const {
  const unsigned Width = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  const unsigned StateOffset = Width == 4 ? 28 : 48;
  auto Read = [&](unsigned Offset) {
    return readKernelPointer(CPU, Address + Offset, Services.Transferred,
                             "uart_driver");
  };
  auto MatchName = [&](unsigned Offset,
                       llvm::StringRef Expected) -> llvm::Error {
    auto Pointer = Read(Offset);
    if (!Pointer)
      return Pointer.takeError();
    auto Name = Services.string(CPU, *Pointer, Expected.size() + 1);
    if (!Name)
      return Name.takeError();
    if (*Name != Expected)
      return failure("uart_driver name mismatch");
    return llvm::Error::success();
  };
  if (auto E = MatchName(Width, Driver))
    return E;
  if (auto E = MatchName(2 * Width, Device))
    return E;

  auto Module = Read(0);
  if (!Module)
    return Module.takeError();
  if (*Module != Owner)
    return failure("uart_driver owner mismatch");
  // Only inspect defined fields. There is LP64 padding after nr and a
  // possible Android reserved word following the two output pointers.
  uint8_t Numbers[12];
  write32le(Numbers, Major);
  write32le(Numbers + 4, Minor);
  write32le(Numbers + 8, Lines);
  auto Valid = Services.matchesInput(CPU, Address + 3 * Width, Numbers,
                                     "uart_driver range");
  if (!Valid)
    return Valid.takeError();
  if (!*Valid)
    return failure("uart_driver major, minor or nr mismatch");
  auto Cons = Read(StateOffset - Width);
  if (!Cons)
    return Cons.takeError();
  if (*Cons)
    return failure("uart_driver console is not supported");
  auto Pair = [&](bool Live) {
    std::vector<uint8_t> Values(2 * Width);
    if (Live) {
      if (Width == 4) {
        write32le(Values.data(), uint32_t(State));
        write32le(Values.data() + 4, uint32_t(TTY));
      } else {
        write64le(Values.data(), State);
        write64le(Values.data() + 8, TTY);
      }
    }
    return Values;
  };
  auto Same = Services.matchesInput(CPU, Address + StateOffset, Pair(Removing),
                                    "uart_driver state");
  if (!Same)
    return Same.takeError();
  if (!*Same)
    return failure("uart_driver state or tty_driver mismatch");
  if (!State)
    return llvm::Error::success();
  if (!Removing) {
    for (uint64_t H : {State, TTY})
      if (auto E = KernelDrivers::checkUnmapped(CPU, H, "uart_driver"))
        return E;
  }
  return Services.store(CPU, Address + StateOffset, Pair(!Removing));
}

void KernelDrivers::UART::report(j::Object &O) const {
  O["driver_name"] = Driver;
  O["dev_name"] = Device;
  O["major"] = Major;
  O["minor"] = Minor;
  O["nr"] = Lines;
  if (State) {
    O["state"] = "0x" + llvm::utohexstr(State);
    O["tty_driver"] = "0x" + llvm::utohexstr(TTY);
  }
}
} // namespace neverd::emulation::linux_supervisor
