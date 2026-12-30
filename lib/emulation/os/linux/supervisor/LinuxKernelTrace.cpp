//===- LinuxKernelTrace.cpp - Guest trace array references ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Track acquisition, explicit event selection and release of a trace array
/// reference. The instance is an opaque guest handle, not a trace buffer.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
using namespace execution_json;
namespace j = llvm::json;

bool KernelDrivers::traceHelper(llvm::StringRef Name) {
  return Name == "trace_array_get_by_name" || Name == "trace_array_put" ||
         Name == "trace_array_set_clr_event";
}

llvm::Error KernelDrivers::decodeTrace(const j::Object &O) {
  if (auto E = keys(O, {"trace_array", "systems", "instance", "events"}))
    return E;
  auto Name = text(O, "trace_array", MaxNameBytes);
  if (!Name)
    return Name.takeError();
  auto Handle = number(O.get("instance"), "trace instance");
  if (!Handle)
    return Handle.takeError();
  if (*Handle >= CacheHandleBase && *Handle - CacheHandleBase < PageSize)
    return failure("trace instance aliases kmalloc_caches");
  if (auto E = checkHandle(*Handle, "trace instance"))
    return E;
  for (const auto &R : Records)
    if (std::holds_alternative<TraceInstance>(R.Resource) && R.Symbol == *Name)
      return failure("duplicate trace_array name");

  TraceInstance T;
  T.Handle = *Handle;
  if (const auto *V = O.get("systems")) {
    if (V->getAsNull()) {
      T.Systems.emplace();
    } else {
      auto Systems = text(O, "systems", MaxNameBytes);
      if (!Systems)
        return Systems.takeError();
      T.Systems = std::move(*Systems);
    }
  }
  if (O.get("events")) {
    const auto *Events = O.getArray("events");
    if (!T.Handle || !Events || Events->empty() || Events->size() > 64)
      return failure(
          "trace_array events require an instance and 1 to 64 selections");
    for (const auto &V : *Events) {
      const auto *Event = V.getAsObject();
      if (!Event)
        return failure("expected a trace_array event selection");
      if (auto E = keys(*Event, {"system", "event", "enable", "errno"}))
        return E;
      auto System = text(*Event, "system", MaxNameBytes);
      if (!System)
        return System.takeError();
      auto Label = text(*Event, "event", MaxNameBytes, false);
      if (!Label)
        return Label.takeError();
      auto Enable = Event->getBoolean("enable");
      auto Error = number(Event->get("errno"), "trace event errno");
      if (!Error)
        return Error.takeError();
      if (!Enable || *Error > 4095)
        return failure("invalid trace_array enable or errno");
      T.Changes.push_back(
          {std::move(*System), std::move(*Label), *Enable, unsigned(*Error)});
    }
  }
  Record R;
  R.Kind = "trace_array";
  R.Symbol = std::move(*Name);
  R.Resource = std::move(T);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::TraceInstance::report(j::Object &O) const {
  O["instance"] = "0x" + llvm::utohexstr(Handle);
  if (Systems) {
    if (Systems->empty())
      O["systems"] = nullptr;
    else
      O["systems"] = *Systems;
  }
  if (Changes.empty())
    return;
  j::Array Events;
  for (size_t Index = 0; Index < Changes.size(); ++Index) {
    const auto &C = Changes[Index];
    j::Object Row{{"system", C.System},
                  {"enable", C.Enable},
                  {"errno", C.Error},
                  {"consumed", Index < Consumed}};
    if (!C.Event.empty())
      Row["event"] = C.Event;
    Events.push_back(std::move(Row));
  }
  O["events"] = std::move(Events);
}

llvm::Expected<bool> KernelDrivers::handleTrace(KernelServices &Services,
                                                ExecutionBackend &CPU,
                                                const IntegerABI &ABI,
                                                llvm::StringRef Name,
                                                llvm::ArrayRef<uint64_t> Args) {
  auto Check = [&](uint64_t Address, llvm::StringRef Expected,
                   llvm::StringRef Field) -> llvm::Error {
    if (Expected.empty() && !Address)
      return llvm::Error::success();
    if (Expected.empty() || !Address)
      return registrationError(Name, "trace " + Field + " pointer mismatch");
    auto Actual = Services.string(CPU, Address, Expected.size() + 1);
    if (!Actual)
      return Actual.takeError();
    if (*Actual != Expected)
      return registrationError(Name, "trace " + Field + " mismatch");
    return llvm::Error::success();
  };
  if (Name == "trace_array_get_by_name") {
    if (Next == Records.size())
      return registrationError(Name,
                               "driver registration observations exhausted");
    auto &R = Records[Next];
    auto *T = std::get_if<TraceInstance>(&R.Resource);
    if (!T)
      return registrationError(Name,
                               "unexpected trace_array acquisition order");
    if (auto E = Check(Args[0], R.Symbol, "name"))
      return std::move(E);
    // include/linux/trace.h added an optional list of systems to the ABI.
    // Never read a second argument from the one-argument call.
    if (T->Systems)
      if (auto E = Check(Args[1], *T->Systems, "systems"))
        return std::move(E);
    if (auto E = checkUnmapped(CPU, T->Handle, "trace instance"))
      return std::move(E);
    if (auto E = CPU.writeRegister(ABI.info().Result, {T->Handle, 0}))
      return std::move(E);
    ++Next;
    return true;
  }

  for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
    auto *T = std::get_if<TraceInstance>(&R.Resource);
    if (!T || !R.active() || T->Handle != Args[0])
      continue;
    if (Name == "trace_array_put") {
      R.Released = ++Releases;
      return true;
    }
    if (T->Consumed == T->Changes.size())
      return registrationError(Name, "trace event observations exhausted");
    const auto &C = T->Changes[T->Consumed];
    if (auto E = Check(Args[1], C.System, "system"))
      return std::move(E);
    if (auto E = Check(Args[2], C.Event, "event"))
      return std::move(E);
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Enable = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Enable)
      return Enable.takeError();
    if (uint8_t(*Enable) != C.Enable)
      return registrationError(Name, "trace event enable mismatch");
    if (auto E =
            CPU.writeRegister(ABI.info().Result,
                              {(-uint64_t(C.Error)) & ABI.info().wordMax(), 0}))
      return std::move(E);
    ++T->Consumed;
    return true;
  }
  return failure("no matching active trace instance for " + Name);
}
} // namespace neverd::emulation::linux_supervisor
