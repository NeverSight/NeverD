//===- LinuxKernelIRQActions.cpp - Guest IRQ ownership ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay request_threaded_irq and its device-managed wrapper. Registered
/// callbacks are checked guest identities. No interrupt is raised or routed.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

// Linux include/linux/interrupt.h. This subset has no per-CPU IRQs or
// conditional oneshot conversion.
constexpr uint32_t Trigger = 0x0f, Shared = 0x80, OneShot = 0x2000;
constexpr uint32_t NoSuspend = 0x4000, NoThread = 0x10000;
constexpr uint32_t CondSuspend = 0x40000, NoAutoEnable = 0x80000;
constexpr uint32_t Supported = Trigger | Shared | 0x800 | OneShot | NoSuspend |
                               NoThread | CondSuspend | NoAutoEnable;
} // namespace

bool KernelDrivers::irqActionHelper(llvm::StringRef Name) {
  return Name == "request_threaded_irq" || Name == "free_irq" ||
         Name == "devm_request_threaded_irq" || Name == "devm_free_irq";
}

llvm::Error KernelDrivers::decodeIRQAction(const j::Object &O) {
  if (auto E = keys(O, {"irq_action", "irq", "handler", "thread_fn", "flags",
                        "dev_id", "dev_id_symbol", "device", "errno",
                        "dependency_id"}))
    return E;
  auto Name = text(O, "irq_action", MaxNameBytes);
  if (!Name)
    return Name.takeError();
  auto IRQ = number(O.get("irq"), "irq");
  if (!IRQ)
    return IRQ.takeError();
  auto Flags = number(O.get("flags"), "flags");
  if (!Flags)
    return Flags.takeError();
  auto Error = number(O.get("errno"), "errno");
  if (!Error)
    return Error.takeError();
  if (*IRQ >= (1ULL << 31) || (*Flags & ~uint64_t(Supported)) || *Error > 4095)
    return failure("unsupported irq_action number, flags or errno");

  Record R;
  if (auto E = R.readDependency(O))
    return E;
  R.Kind = "irq_action";
  R.Symbol = std::move(*Name);
  R.Error = unsigned(*Error);
  IRQAction A;
  A.IRQ = uint32_t(*IRQ);
  A.Flags = uint32_t(*Flags);
  auto Symbol = [&](llvm::StringRef Key, std::string &Dest) -> llvm::Error {
    if (O.get(Key)) {
      auto S = text(O, Key, MaxNameBytes);
      if (!S)
        return S.takeError();
      Dest = std::move(*S);
    }
    return llvm::Error::success();
  };
  if (auto E = Symbol("handler", A.Handler.Symbol))
    return E;
  if (auto E = Symbol("thread_fn", A.Thread.Symbol))
    return E;
  if (auto E = Symbol("dev_id_symbol", A.DevIDSymbol))
    return E;
  if ((A.Handler.Symbol.empty() && A.Thread.Symbol.empty()) ||
      (!A.Thread.Symbol.empty() && (A.Flags & NoThread)))
    return failure("invalid irq_action handlers");
  if (A.DevIDSymbol.empty() != (O.get("dev_id") != nullptr))
    return failure("irq_action requires exactly one dev_id or dev_id_symbol");
  if (O.get("dev_id")) {
    auto ID = number(O.get("dev_id"), "dev_id");
    if (!ID)
      return ID.takeError();
    if (*ID > UINT64_MAX - 4095)
      return failure("invalid irq_action dev_id");
    A.DevID = *ID;
  }
  if (O.get("device")) {
    if (auto E = positive(O, "device", A.Device, UINT64_MAX - 4095))
      return E;
  }
  if (((A.Flags & Shared) &&
       ((!A.DevID && A.DevIDSymbol.empty()) || (A.Flags & NoAutoEnable))) ||
      ((A.Flags & CondSuspend) &&
       (!(A.Flags & Shared) || (A.Flags & NoSuspend))))
    return failure("incompatible irq_action sharing or suspend flags");
  R.Resource = std::move(A);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

llvm::Expected<bool>
KernelDrivers::handleIRQAction(KernelServices &Services, ExecutionBackend &CPU,
                               const IntegerABI &ABI, llvm::StringRef Name,
                               llvm::ArrayRef<uint64_t> Args) {
  const bool Managed = Name.starts_with("devm_");
  const unsigned Base = Managed ? 1 : 0;
  const auto IRQ = uint32_t(Args[Base]);
  const auto Device = Managed ? Args[0] : 0;
  auto Live = llvm::MutableArrayRef(Records).take_front(Next);
  auto Return = [&](uint64_t Result) {
    return CPU.writeRegister(ABI.info().Result,
                             {Result & ABI.info().wordMax(), 0});
  };
  if (Name == "free_irq" || Name == "devm_free_irq") {
    for (auto &R : Live) {
      auto *A = std::get_if<IRQAction>(&R.Resource);
      if (!A || !R.active() || A->IRQ != IRQ || A->DevID != Args[Base + 1] ||
          bool(A->Device) != Managed || A->Device != Device)
        continue;
      // free_irq returns the original name pointer. devm_free_irq is void.
      if (!Managed)
        if (auto E = Return(A->NameAddress))
          return std::move(E);
      R.Released = ++Releases;
      return true;
    }
    return failure("no matching active irq_action for " + Name);
  }

  if (Next == Records.size())
    return registrationError(Name,
                             "driver registration observations exhausted");
  Record &R = Records[Next];
  auto *A = std::get_if<IRQAction>(&R.Resource);
  if (!A || bool(A->Device) != Managed || A->Device != Device || A->IRQ != IRQ)
    return registrationError(Name,
                             "unexpected irq_action number, device or order");

  // Read the remaining three or four words through the selected guest ABI.
  // i386 spills after ECX and SysV AMD64 spills the managed dev_id.
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  uint64_t Words[7] = {Args[0], Args[1], Args[2]};
  for (unsigned N = 3; N < Base + 6; ++N) {
    auto V = ABI.readArgument(CPU, (*SP)[0], N);
    if (!V)
      return V.takeError();
    Words[N] = *V;
  }
  if (Words[Base + 1] != A->Handler.Address ||
      Words[Base + 2] != A->Thread.Address)
    return registrationError(Name, "irq_action callback mismatch");
  if (Words[Base + 3] != A->Flags || Words[Base + 5] != A->DevID)
    return registrationError(Name, "irq_action flags or dev_id mismatch");
  auto Label = Services.string(CPU, Words[Base + 4], MaxNameBytes + 1);
  if (!Label)
    return Label.takeError();
  if (*Label != R.Symbol)
    return registrationError(Name, "irq_action name mismatch");

  // A recorded request failure consumes its observation without creating a
  // new owner. Successful shared registrations need distinct release keys.
  if (!R.Error)
    for (const auto &Prior : Live) {
      auto *P = std::get_if<IRQAction>(&Prior.Resource);
      if (!P || !Prior.active() || P->IRQ != IRQ)
        continue;
      if (!(A->Flags & P->Flags & Shared) || A->DevID == P->DevID ||
          ((A->Flags ^ P->Flags) & (Trigger | OneShot)))
        return failure("incompatible active irq_action on shared IRQ");
    }
  if (auto E = Return(uint64_t(0) - R.Error))
    return std::move(E);
  A->NameAddress = Words[Base + 4];
  ++Next;
  return true;
}

void KernelDrivers::IRQAction::report(j::Object &O) const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  O["irq"] = IRQ;
  O["flags"] = Hex(Flags);
  O["dev_id"] = Hex(DevID);
  if (!DevIDSymbol.empty())
    O["dev_id_symbol"] = DevIDSymbol;
  if (Device)
    O["device"] = Hex(Device);
  if (NameAddress)
    O["name_address"] = Hex(NameAddress);
  if (!Handler.Symbol.empty()) {
    O["handler"] = Handler.Symbol;
    O["handler_address"] = Hex(Handler.Address);
  }
  if (!Thread.Symbol.empty()) {
    O["thread_fn"] = Thread.Symbol;
    O["thread_fn_address"] = Hex(Thread.Address);
  }
}

} // namespace neverd::emulation::linux_supervisor
