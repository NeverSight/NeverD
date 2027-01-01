//===- LinuxKernelTTY.cpp - Serial driver lifetimes ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay the allocation, registration and last put of a serial tty_driver.
/// No port is opened. Only dynamically created devices are supported so there
/// are no per-line callbacks during registration.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <iterator>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using namespace llvm::support::endian;

// In the supported LP64 layouts, the first 56 bytes have common fields
// after kref. Kernels using enum tty_driver_type have two wider type fields.
constexpr uint32_t Magic = 0x5402, Installed = 1, RawDynamic = 4 | 8;
// RESET_SAVED_TERMIOS only affects reuse of a minor on port registration.
constexpr uint32_t ResetSaved = 1u << 9;
constexpr uint32_t MaxLines = 4096, MinorCount = 1 << 20;
constexpr size_t DriverBytes = 256; // includes room for Android KABI slots
constexpr uint32_t GFPZero = 0x100;

// x86 and arm64 both use the asm-generic CBAUD encoding. Linux keeps
// the numeric speeds even when it can report a nearby standard rate.
void encodeBaud(uint8_t *Termios, uint32_t Input, uint32_t Output) {
  constexpr uint32_t Other = 0x1000, Mask = 0x100f;
  const auto Flags = read32le(Termios + 8);
  const auto OldIn = (Flags >> 16) & Mask;
  const bool ExactOut = (Flags & Mask) == Other;
  const bool ExactIn = OldIn == Other || (!OldIn && ExactOut);
  if (!Output)
    Input = 0;
  auto Baud = [](uint32_t Rate, bool Exact) -> uint32_t {
    constexpr uint32_t Standard[] = {
        0,       50,      75,      110,     134,     150,     200,    300,
        600,     1200,    1800,    2400,    4800,    9600,    19200,  38400,
        57600,   115200,  230400,  460800,  500000,  576000,  921600, 1000000,
        1152000, 1500000, 2000000, 2500000, 3000000, 3500000, 4000000};
    const uint32_t Margin = Exact ? 0 : Rate / 50;
    for (uint32_t I = 0; I != std::size(Standard); ++I)
      if (Standard[I] >= Rate - Margin && Standard[I] <= Rate + Margin)
        return I < 16 ? I : Other + (I - 15);
    return Other;
  };
  const uint32_t In = Baud(Input, ExactIn), Out = Baud(Output, ExactOut);
  const bool Separate = OldIn || (In == Other ? Input != Output : In != Out);
  const auto Control = (Flags & ~(Mask | (Mask << 16))) | Out;
  write32le(Termios + 8, Separate ? Control | (In << 16) : Control);
  write32le(Termios + 36, Input);
  write32le(Termios + 40, Output);
}

struct Offsets {
  unsigned KRef, Flags, TTYs, Ops;
  uint32_t Type;
  bool Wide;
};
} // namespace

llvm::StringRef KernelDrivers::TTYAllocation::layoutName() const {
  switch (Format) {
  case Layout::Magic:
    return "lp64-magic";
  case Layout::Short:
    return "lp64-short";
  case Layout::Enum:
    return "lp64-enum";
  }
  llvm_unreachable("invalid tty_driver layout");
}

llvm::Error KernelDrivers::decodeTTY(const j::Object &O) {
  Record R;
  auto Errno = number(O.get("errno"), "errno");
  if (!Errno)
    return Errno.takeError();
  if (*Errno > 4095)
    return failure("invalid TTY errno");
  R.Error = static_cast<unsigned>(*Errno);
  if (O.get("tty_alloc")) {
    if (auto E = keys(O, {"tty_alloc", "flags", "layout", "errno"}))
      return E;
    auto Lines = number(O.get("tty_alloc"), "tty_alloc");
    if (!Lines)
      return Lines.takeError();
    auto Flags = number(O.get("flags"), "flags");
    if (!Flags)
      return Flags.takeError();
    if (!*Lines || *Lines > MaxLines ||
        (*Flags && *Flags != RawDynamic && *Flags != (RawDynamic | ResetSaved)))
      return failure("unsupported TTY line count or allocation flags");
    TTYAllocation A{};
    A.Lines = static_cast<uint32_t>(*Lines);
    A.Flags = static_cast<uint32_t>(*Flags);
    auto Layout = O.getString("layout");
    if (Layout == "lp64-magic")
      A.Format = TTYAllocation::Layout::Magic;
    else if (Layout == "lp64-short")
      A.Format = TTYAllocation::Layout::Short;
    else if (Layout == "lp64-enum")
      A.Format = TTYAllocation::Layout::Enum;
    else
      return failure("expected TTY layout lp64-magic, lp64-short or lp64-enum");
    R.Resource = A;
  } else {
    if (auto E = keys(O, {"tty", "driver_name", "ops", "major", "minor_start",
                          "assigned_major", "errno"}))
      return E;
    auto Name = text(O, "tty", MaxNameBytes);
    if (!Name)
      return Name.takeError();
    auto Driver = text(O, "driver_name", MaxNameBytes);
    if (!Driver)
      return Driver.takeError();
    auto Ops = text(O, "ops", MaxNameBytes);
    if (!Ops)
      return Ops.takeError();
    auto Major = number(O.get("major"), "major");
    if (!Major)
      return Major.takeError();
    auto Minor = number(O.get("minor_start"), "minor_start");
    if (!Minor)
      return Minor.takeError();
    if (*Major >= 512 || *Minor >= MinorCount)
      return failure("invalid TTY device number");
    TTYRegistration T;
    T.DriverName = std::move(*Driver);
    T.Operations = std::move(*Ops);
    T.Major = static_cast<uint32_t>(*Major);
    T.Minor = static_cast<uint32_t>(*Minor);
    if (!*Major && !R.Error) {
      auto Assigned = number(O.get("assigned_major"), "assigned_major");
      if (!Assigned)
        return Assigned.takeError();
      if (!*Assigned || *Assigned >= 512)
        return failure("invalid assigned TTY major");
      T.Assigned = static_cast<uint32_t>(*Assigned);
    } else if (O.get("assigned_major"))
      return failure(
          "assigned_major requires successful dynamic TTY registration");
    R.Symbol = std::move(*Name);
    R.Resource = std::move(T);
  }
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::Record::reportTTY(j::Object &O) const {
  O["errno"] = Error;
  if (Address)
    O["address"] = "0x" + llvm::utohexstr(Address);
  if (const auto *A = std::get_if<TTYAllocation>(&Resource)) {
    O["tty_alloc"] = A->Lines;
    O["flags"] = "0x" + llvm::utohexstr(A->Flags);
    O["layout"] = A->layoutName();
  } else {
    const auto &T = std::get<TTYRegistration>(Resource);
    O["tty"] = Symbol;
    O["driver_name"] = T.DriverName;
    O["ops"] = T.Operations;
    O["ops_address"] = "0x" + llvm::utohexstr(T.Ops);
    O["major"] = T.Major;
    O["minor_start"] = T.Minor;
    if (T.Assigned)
      O["assigned_major"] = T.Assigned;
  }
}

llvm::Expected<bool> KernelDrivers::handleTTY(KernelServices &Services,
                                              ExecutionBackend &CPU,
                                              const IntegerABI &ABI,
                                              llvm::StringRef Name,
                                              llvm::ArrayRef<uint64_t> Args) {
  using Layout = TTYAllocation::Layout;
  constexpr auto Source = KernelHeap::Allocator::TTY;
  auto Fields = [](Layout L) -> Offsets {
    if (L == Layout::Enum)
      return {0, 112, 136, 168, 2, true};
    return {L == Layout::Magic ? 4u : 0u, 104, 128, 160, 3, false};
  };
  auto Finish = [&](uint64_t Result) -> llvm::Expected<bool> {
    if (auto E = CPU.writeRegister(ABI.info().Result, {Result, 0}))
      return std::move(E);
    ++Next;
    return true;
  };
  if (Name == "__tty_alloc_driver") {
    if (Next >= Records.size())
      return registrationError(Name, "missing TTY allocation record");
    auto &R = Records[Next];
    auto *A = std::get_if<TTYAllocation>(&R.Resource);
    if (!A || static_cast<uint32_t>(Args[0]) != A->Lines || Args[1] != Owner ||
        Args[2] != A->Flags)
      return registrationError(
          Name, "TTY allocation order, lines, owner or flags mismatch");
    if (R.Error)
      return Finish(uint64_t(0) - R.Error);
    // Keep cdevs, ttys, ports and termios as distinct zeroed arrays in one
    // owned arena. No host object or guest allocator can release this block.
    const uint64_t Bytes = uint64_t(A->Lines) * 8;
    auto P = Services.Heap.allocate(CPU, DriverBytes + 4 * Bytes, GFPZero,
                                    Services.Transferred, {}, Source);
    if (!P)
      return P.takeError();
    if (!*P)
      return failure("TTY allocation exceeds the declared heap");
    const auto F = Fields(A->Format);
    uint8_t Data[DriverBytes] = {};
    if (F.KRef)
      write32le(Data, Magic);
    write32le(Data + F.KRef, 1);
    write64le(Data + 8, *P + DriverBytes);
    write64le(Data + 16, Owner);
    write32le(Data + 52, A->Lines);
    write64le(Data + F.Flags, A->Flags);
    for (unsigned I = 0; I < 3; ++I)
      write64le(Data + F.TTYs + I * 8, *P + DriverBytes + (I + 1) * Bytes);
    if (auto E = Services.store(CPU, *P, Data))
      return std::move(E);
    R.Address = *P;
    return Finish(*P);
  }

  const bool SetBaud = Name == "tty_termios_encode_baud_rate";
  uint64_t Address = Args[0];
  Record *Allocation = nullptr, *Registered = nullptr;
  for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
    if (!R.active())
      continue;
    if (const auto *A = std::get_if<TTYAllocation>(&R.Resource)) {
      const unsigned Offset = SetBaud ? (Fields(A->Format).Wide ? 64 : 60) : 0;
      if (R.Address + Offset == Args[0]) {
        Allocation = &R;
        Address = R.Address;
      }
    } else if (R.Address == Address &&
               std::holds_alternative<TTYRegistration>(R.Resource))
      Registered = &R;
  }
  if (!Allocation)
    return failure("TTY operation requires a live allocation");
  auto &A = std::get<TTYAllocation>(Allocation->Resource);
  const auto F = Fields(A.Format);
  uint8_t Data[DriverBytes];
  if (sizeof(Data) >
      limits::emulation::kLinuxKernelMaxServiceBytes - Services.Transferred)
    return failure("TTY memory helper budget exhausted");
  if (auto E = CPU.read(Address, Data))
    return std::move(E);
  Services.Transferred += sizeof(Data);
  if ((F.KRef && read32le(Data) != Magic) || read32le(Data + F.KRef) != 1 ||
      read64le(Data + 16) != Owner || read32le(Data + 52) != A.Lines)
    return failure("TTY owner, reference count or line count changed");
  if (read64le(Data + 8) != Address + DriverBytes)
    return failure("TTY cdev array changed");
  for (unsigned I = 0; I < 3; ++I)
    if (read64le(Data + F.TTYs + I * 8) !=
        Address + DriverBytes + (I + 1) * uint64_t(A.Lines) * 8)
      return failure("TTY line array changed");
  const auto Flags = read64le(Data + F.Flags);
  const uint32_t Required = A.Flags ? A.Flags : RawDynamic;
  if (SetBaud) {
    if (A.Installed)
      return failure("TTY initial baud rate must precede registration");
    auto *Termios = Data + (F.Wide ? 64 : 60);
    encodeBaud(Termios, static_cast<uint32_t>(Args[1]),
               static_cast<uint32_t>(Args[2]));
    if (auto E =
            Services.store(CPU, Args[0], llvm::ArrayRef<uint8_t>(Termios, 44)))
      return std::move(E);
    return true;
  }
  if (A.Installed && Flags != (Required | Installed))
    return failure("installed TTY flags changed");
  if (Name == "tty_driver_kref_put") {
    if (Registered)
      return failure("TTY must be unregistered before the last put");
    if (!A.Installed && Flags != A.Flags && Flags != Required)
      return failure("unsupported TTY release flags");
    if (auto E = Services.Heap.release(CPU, Address, 0, Services.Transferred,
                                       {}, Source))
      return std::move(E);
    Allocation->Released = ++Releases;
    return true;
  }
  if (Name == "tty_unregister_driver") {
    if (!Registered)
      return failure("no matching active TTY registration");
    Registered->Released = ++Releases;
    return true;
  }
  if (A.Installed || Next >= Records.size())
    return registrationError(Name, "missing or duplicate TTY registration");
  auto &R = Records[Next];
  auto *T = std::get_if<TTYRegistration>(&R.Resource);
  if (!T || Flags != Required || read64le(Data + F.Ops) != T->Ops ||
      read32le(Data + 44) != T->Major || read32le(Data + 48) != T->Minor ||
      A.Lines > MinorCount - T->Minor)
    return registrationError(
        Name,
        "TTY registration order, flags, operations or device number mismatch");
  const uint32_t Type = F.Wide ? read32le(Data + 56) : read16le(Data + 56);
  const uint32_t Subtype = F.Wide ? read32le(Data + 60) : read16le(Data + 58);
  if (Type != F.Type || Subtype != 1)
    return failure("TTY registration requires a normal serial driver");
  auto Driver =
      Services.string(CPU, read64le(Data + 24), T->DriverName.size() + 1);
  if (!Driver)
    return Driver.takeError();
  auto Device = Services.string(CPU, read64le(Data + 32), R.Symbol.size() + 1);
  if (!Device)
    return Device.takeError();
  if (*Driver != T->DriverName || *Device != R.Symbol)
    return registrationError(Name, "TTY driver or device name mismatch");
  if (!R.Error) {
    if (!characterRangeAvailable(T->majorNumber(), T->Minor, A.Lines,
                                 T->Assigned != 0))
      return failure("TTY device numbers already in use");
    // Keep the guest's operations and termios intact. The installed bit
    // stays set through unregister until tty_driver_kref_put.
    write32le(Data + 44, T->majorNumber());
    write64le(Data + F.Flags, Flags | Installed);
    if (auto E = Services.store(CPU, Address, Data))
      return std::move(E);
    A.Installed = true;
    T->Lines = A.Lines;
  }
  R.Address = Address;
  return Finish(uint64_t(0) - R.Error);
}
} // namespace neverd::emulation::linux_supervisor
