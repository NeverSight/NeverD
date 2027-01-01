//===- ProcessLinuxTimeJSON.cpp - Lossless explicit clock inputs ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ProcessLinuxTimeJSON.h"

#include "../os/linux/kernel/LinuxTime.h"
#include "ProcessJSONInteger.h"

#include "neverd/emulation/ProcessReportFields.h"

namespace neverd::emulation {
namespace {
namespace field = process_report;
llvm::Error invalid(llvm::StringRef Name) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 field::LinuxTimeOptions + Name);
}
llvm::Expected<int64_t> integer(const llvm::json::Value &V,
                                llvm::StringRef Name, bool Narrow = false) {
  if (Narrow) {
    if (auto Number = process_json::integer<int32_t>(V))
      return *Number;
  } else if (auto Number = process_json::integer<int64_t>(V))
    return *Number;
  return invalid(Name);
}
} // namespace
llvm::Expected<LinuxTimeOptions>
linuxTimeOptionsFromJSON(const llvm::json::Value &Value) {
  const auto *Object = Value.getAsObject();
  if (!Object)
    return invalid(field::LinuxTime);
  LinuxTimeOptions Out;
  for (const auto &[Key, V] : *Object) {
    llvm::StringRef Name = Key;
    if (Name == field::AdvanceOnIdle || Name == field::AlarmRTC) {
      auto Enabled = V.getAsBoolean();
      if (!Enabled)
        return invalid(Name);
      if (Name == field::AdvanceOnIdle)
        Out.AdvanceOnIdle = *Enabled;
      else
        Out.AlarmRTC = *Enabled;
    } else if (Name == field::HRTimerResolutionNS || Name == field::TickHz) {
      auto Number = process_json::integer<uint32_t>(V);
      if (!Number)
        return invalid(Name);
      if (Name == field::HRTimerResolutionNS)
        Out.HRTimerResolutionNS = *Number;
      else
        Out.TickHz = *Number;
    } else if (Name == field::NanosecondsPerInstruction) {
      auto Rate = process_json::integer<uint64_t>(V);
      if (!Rate)
        return invalid(Name);
      Out.NanosecondsPerInstruction = *Rate;
    } else if (Name == field::Clocks) {
      const auto *Clocks = V.getAsArray();
      if (!Clocks || Clocks->size() > linux_model::TimeClockLimit)
        return invalid(Name);
      for (const auto &Clock : *Clocks) {
        const auto *C = Clock.getAsObject();
        if (!C || C->size() != 3 || !C->get(field::ClockID) ||
            !C->get(field::Seconds) || !C->get(field::Nanoseconds))
          return invalid(Name);
        auto ID = integer(*C->get(field::ClockID), field::ClockID, true);
        if (!ID)
          return ID.takeError();
        auto Sec = integer(*C->get(field::Seconds), field::Seconds);
        if (!Sec)
          return Sec.takeError();
        auto NSec = integer(*C->get(field::Nanoseconds), field::Nanoseconds);
        if (!NSec)
          return NSec.takeError();
        if (!Out.Clocks.emplace(*ID, LinuxTimespec{*Sec, *NSec}).second)
          return invalid(field::ClockID);
      }
    } else if (Name == field::Timezone) {
      const auto *Zone = V.getAsObject();
      if (!Zone || Zone->size() != 2 || !Zone->get(field::MinutesWest) ||
          !Zone->get(field::DSTTime))
        return invalid(Name);
      auto West =
          integer(*Zone->get(field::MinutesWest), field::MinutesWest, true);
      if (!West)
        return West.takeError();
      auto DST = integer(*Zone->get(field::DSTTime), field::DSTTime, true);
      if (!DST)
        return DST.takeError();
      Out.Timezone = LinuxTimezone{static_cast<int32_t>(*West),
                                   static_cast<int32_t>(*DST)};
    } else {
      return invalid(Name);
    }
  }
  if (auto E = linux_model::validateTimeOptions(Out))
    return std::move(E);
  return Out;
}
} // namespace neverd::emulation
