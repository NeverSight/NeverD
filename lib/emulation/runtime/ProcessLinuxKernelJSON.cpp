//===- ProcessLinuxKernelJSON.cpp - Explicit absent interfaces
//-------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ProcessLinuxKernelJSON.h"

#include "../os/linux/LinuxGKI.h"
#include "../os/linux/kernel/LinuxKernelAvailability.h"
#include "ProcessJSONInteger.h"

#include "neverd/emulation/Limits.h"
#include "neverd/emulation/ProcessReportFields.h"
namespace neverd::emulation {
namespace {
namespace field = process_report;
llvm::Error invalid(llvm::StringRef Name) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 field::LinuxKernelOptions + Name);
}
template <typename T>
bool integerField(const llvm::json::Object &Object, llvm::StringRef Name,
                  T &Result) {
  auto *Value = Object.get(Name);
  if (!Value)
    return false;
  auto N = process_json::integer<T>(*Value);
  if (!N)
    return false;
  Result = *N;
  return true;
}

bool readCPUMap(const llvm::json::Value &V, llvm::StringRef Field,
                std::map<uint32_t, uint32_t> &Out) {
  const auto *Entries = V.getAsArray();
  if (!Entries || Entries->empty() ||
      Entries->size() > linux_model::KernelCPULimit)
    return false;
  for (const auto &Entry : *Entries) {
    const auto *Pair = Entry.getAsObject();
    uint32_t ID, Value;
    if (!Pair || Pair->size() != 2 ||
        !integerField(*Pair, field::KernelCPU, ID) ||
        !integerField(*Pair, Field, Value) || !Out.emplace(ID, Value).second)
      return false;
  }
  return true;
}

bool readCPU(const llvm::json::Value &V, LinuxCPUObservation &CPU) {
  const auto *O = V.getAsObject();
  if (!O || O->size() != (O->get(field::KernelAllowedCPUs) ? 8u : 7u) ||
      !integerField(*O, field::KernelCurrentCPU, CPU.Current) ||
      !integerField(*O, field::KernelCPUNode, CPU.Node) ||
      !integerField(*O, field::KernelNRCPUIds, CPU.NRCPUIds) ||
      !integerField(*O, field::KernelCPUMaskBytes, CPU.MaskBytes) ||
      !integerField(*O, field::KernelConfigured, CPU.Configured) ||
      !integerField(*O, field::KernelOnline, CPU.Online))
    return false;
  const auto *Affinity = O->getArray(field::KernelAffinity);
  if (!Affinity || Affinity->size() > linux_model::KernelCPULimit)
    return false;
  for (const auto &Item : *Affinity) {
    auto ID = process_json::integer<uint32_t>(Item);
    if (!ID || !CPU.Affinity.insert(*ID).second)
      return false;
  }
  const auto *Allowed = O->get(field::KernelAllowedCPUs);
  return !Allowed ||
         readCPUMap(*Allowed, field::KernelCPUNode, CPU.AllowedCPUs);
}

bool readRseq(const llvm::json::Value &V, LinuxRseqObservation &Rseq) {
  const auto *O = V.getAsObject();
  if (!O)
    return false;
  auto ABI = O->getString(field::KernelRseqABI);
  auto Clear = O->getBoolean(field::KernelRseqClear);
  if (!ABI || !Clear)
    return false;
  if (*ABI == "cpu_id")
    Rseq.ABI = LinuxRseqABI::CPUId;
  else if (*ABI == "extended")
    Rseq.ABI = LinuxRseqABI::Extended;
  else if (*ABI == "v2")
    Rseq.ABI = LinuxRseqABI::V2;
  else
    return false;
  Rseq.ClearOnRegister = *Clear;
  if (Rseq.ABI == LinuxRseqABI::CPUId)
    return O->size() == 2;
  const auto *IDs = O->get(field::KernelMMCIDs);
  return O->size() == 3 && IDs &&
         readCPUMap(*IDs, field::KernelMMCID, Rseq.MMCIDs);
}

bool readSysinfo(const llvm::json::Value &V, LinuxSystemInfo &S) {
  const auto *O = V.getAsObject();
  if (!O || O->size() != 12 ||
      !integerField(*O, field::KernelUptime, S.Uptime) ||
      !integerField(*O, field::KernelTotalRAM, S.TotalRAM) ||
      !integerField(*O, field::KernelFreeRAM, S.FreeRAM) ||
      !integerField(*O, field::KernelSharedRAM, S.SharedRAM) ||
      !integerField(*O, field::KernelBufferRAM, S.BufferRAM) ||
      !integerField(*O, field::KernelTotalSwap, S.TotalSwap) ||
      !integerField(*O, field::KernelFreeSwap, S.FreeSwap) ||
      !integerField(*O, field::KernelProcesses, S.Processes) ||
      !integerField(*O, field::KernelTotalHigh, S.TotalHigh) ||
      !integerField(*O, field::KernelFreeHigh, S.FreeHigh) ||
      !integerField(*O, field::KernelMemUnit, S.MemUnit))
    return false;
  const auto *Loads = O->getArray(field::KernelLoads);
  if (!Loads || Loads->size() != S.Loads.size())
    return false;
  for (size_t I = 0; I < S.Loads.size(); ++I) {
    auto Load = process_json::integer<uint64_t>((*Loads)[I]);
    if (!Load)
      return false;
    S.Loads[I] = *Load;
  }
  return true;
}

bool readUsageSample(const llvm::json::Object &O, LinuxUsageSample &Sample) {
  return integerField(O, field::UsageUserNS, Sample.UserNS) &&
         integerField(O, field::UsageSystemNS, Sample.SystemNS) &&
         integerField(O, field::UsageMaxRSSKiB, Sample.MaxRSSKiB) &&
         integerField(O, field::UsageMinorFaults, Sample.MinorFaults) &&
         integerField(O, field::UsageMajorFaults, Sample.MajorFaults) &&
         integerField(O, field::UsageInputBlocks, Sample.InputBlocks) &&
         integerField(O, field::UsageOutputBlocks, Sample.OutputBlocks) &&
         integerField(O, field::UsageVoluntarySwitches,
                      Sample.VoluntarySwitches) &&
         integerField(O, field::UsageInvoluntarySwitches,
                      Sample.InvoluntarySwitches);
}

bool readUsage(const llvm::json::Value &V, LinuxResourceUsage &Usage) {
  const auto *O = V.getAsObject();
  if (!O || O->empty())
    return false;
  for (const auto &[Key, Value] : *O) {
    if (Key == field::UsageElapsedTicks) {
      Usage.ElapsedTicks = process_json::integer<uint64_t>(Value);
      if (!Usage.ElapsedTicks)
        return false;
    } else if (Key == field::ResourceUsageSelf ||
               Key == field::ResourceUsageChildren) {
      const auto *Row = Value.getAsObject();
      auto &Target =
          Key == field::ResourceUsageSelf ? Usage.Self : Usage.Children;
      if (!Row || Row->size() != 9 || !readUsageSample(*Row, Target.emplace()))
        return false;
    } else if (Key == field::Threads) {
      const auto *List = Value.getAsArray();
      if (!List || List->empty() || List->size() > linux_model::KernelTaskLimit)
        return false;
      for (const auto &Entry : *List) {
        const auto *Row = Entry.getAsObject();
        uint32_t ID;
        LinuxUsageSample Sample;
        if (!Row || Row->size() != 10 ||
            !integerField(*Row, field::KernelTaskID, ID) ||
            !readUsageSample(*Row, Sample) ||
            !Usage.Threads.emplace(ID, Sample).second)
          return false;
      }
    } else {
      return false;
    }
  }
  return true;
}

bool readScheduling(const llvm::json::Value &V, LinuxKernelOptions &Out) {
  const auto *List = V.getAsArray();
  if (!List || List->empty() || List->size() > linux_model::KernelTaskLimit)
    return false;
  for (const auto &Value : *List) {
    const auto *Row = Value.getAsObject();
    LinuxSchedulingObservation Sample;
    uint32_t ID;
    if (!Row || !integerField(*Row, field::KernelTaskID, ID) ||
        !integerField(*Row, field::SchedulingPolicy, Sample.Policy) ||
        !integerField(*Row, field::SchedulingPriority, Sample.Priority))
      return false;
    auto Reset = Row->getBoolean(field::SchedulingReset);
    const auto *Attr = Row->getObject(field::SchedulingAttributes);
    const auto *RR = Row->get(field::SchedulingRRIntervalNS);
    if (RR) {
      Sample.RRIntervalNS = process_json::integer<uint64_t>(*RR);
      if (!Sample.RRIntervalNS)
        return false;
    }
    if (!Reset ||
        Row->size() != 4u + unsigned(Attr != nullptr) + unsigned(RR != nullptr))
      return false;
    Sample.ResetOnFork = *Reset;
    if (Attr) {
      auto &A = Sample.Attributes.emplace();
      if (Attr->size() != 6 ||
          !integerField(*Attr, field::SchedulingRuntimeNS, A.RuntimeNS) ||
          !integerField(*Attr, field::SchedulingDeadlineNS, A.DeadlineNS) ||
          !integerField(*Attr, field::SchedulingPeriodNS, A.PeriodNS) ||
          !integerField(*Attr, field::SchedulingUtilMin, A.UtilMin) ||
          !integerField(*Attr, field::SchedulingUtilMax, A.UtilMax) ||
          !integerField(*Attr, field::SchedulingDeadlineFlags, A.DeadlineFlags))
        return false;
    }
    if (!Out.Scheduling.emplace(ID, Sample).second)
      return false;
  }
  return true;
}

std::optional<LinuxUnavailableSyscall> unavailableCall(llvm::StringRef Name) {
  struct Binding {
    llvm::StringRef Label;
    LinuxUnavailableSyscall Kind;
  };
  static constexpr Binding Calls[] = {
#define NEVERD_LINUX_UNAVAILABLE_SYSCALL(Name, Label, X64, ARM, Count)         \
  {Label, LinuxUnavailableSyscall::Name},
#include "neverd/emulation/LinuxUnavailableSyscalls.def"
#undef NEVERD_LINUX_UNAVAILABLE_SYSCALL
  };
  for (const auto &Call : Calls)
    if (Call.Label == Name)
      return Call.Kind;
  return std::nullopt;
}
} // namespace
llvm::Expected<LinuxKernelOptions>
linuxKernelOptionsFromJSON(const llvm::json::Value &Value) {
  const auto *Object = Value.getAsObject();
  if (!Object || Object->empty())
    return invalid(field::LinuxKernel);
  LinuxKernelOptions Out;
  for (const auto &[Key, Entry] : *Object) {
    if (Key == field::GKI) {
      auto Name = Entry.getAsString();
      const auto *Contract = Name ? linux_model::gkiContract(*Name) : nullptr;
      if (!Contract)
        return invalid(field::GKI);
      Out.GKI = Contract->Kernel;
    } else if (Key == field::KernelCPU) {
      if (!readCPU(Entry, Out.CPU.emplace()))
        return invalid(Key);
    } else if (Key == field::KernelRseq) {
      if (!readRseq(Entry, Out.Rseq.emplace()))
        return invalid(Key);
    } else if (Key == field::KernelSysinfo) {
      if (!readSysinfo(Entry, Out.Sysinfo.emplace()))
        return invalid(Key);
    } else if (Key == field::SystemResourceUsage) {
      if (!readUsage(Entry, Out.ResourceUsage.emplace()))
        return invalid(Key);
    } else if (Key == field::KernelScheduling) {
      if (!readScheduling(Entry, Out))
        return invalid(Key);
    } else if (Key == field::KernelPageSize) {
      Out.PageSize = process_json::integer<uint32_t>(Entry);
      if (!Out.PageSize)
        return invalid(Key);
    } else if (Key == field::EventFDExactWrite) {
      Out.EventFDExactWrite = Entry.getAsBoolean();
      if (!Out.EventFDExactWrite)
        return invalid(Key);
    } else if (Key == field::XAttrQueryImport) {
      auto Name = Entry.getAsString();
      if (!Name)
        return invalid(field::XAttrQueryImport);
      if (*Name == "target-before-name")
        Out.XAttrQueryImport = LinuxXAttrQueryImport::TargetBeforeName;
      else if (*Name == "name-before-target")
        Out.XAttrQueryImport = LinuxXAttrQueryImport::NameBeforeTarget;
      else
        return invalid(field::XAttrQueryImport);
    } else if (Key == field::AnonymousVMANames) {
      auto Name = Entry.getAsString();
      if (!Name || *Name != "android-user-pointer")
        return invalid(field::AnonymousVMANames);
      Out.AnonymousVMANames = LinuxAnonymousVMANames::AndroidUserPointer;
    } else if (Key == field::ResidencyObservations) {
      using namespace neverd::limits::emulation;
      const auto *Queries = Entry.getAsArray();
      if (!Queries || Queries->size() > kMaxLinuxResidencyObservations)
        return invalid(Key);
      auto &Observations = Out.ResidencyObservations.emplace();
      uint64_t Total = 0;
      for (const auto &Query : *Queries) {
        const auto *Object = Query.getAsObject();
        if (!Object || Object->size() != 2 || !Object->get(field::Address) ||
            !Object->getArray(field::ResidencyPages))
          return invalid(Key);
        auto Address =
            process_json::integer<uint64_t>(*Object->get(field::Address));
        const auto *Pages = Object->getArray(field::ResidencyPages);
        if (!Address || Pages->empty() ||
            Pages->size() > kMaxLinuxResidencyPages ||
            Pages->size() > kMaxLinuxResidencyObservationBytes - Total)
          return invalid(Key);
        LinuxResidencyObservation Observation;
        Observation.Address = *Address;
        Observation.Pages.reserve(Pages->size());
        for (const auto &Page : *Pages) {
          auto State = Page.getAsInteger();
          if (!State || *State < 0 || *State > 1)
            return invalid(Key);
          Observation.Pages.push_back(uint8_t(*State));
        }
        Total += Pages->size();
        Observations.push_back(std::move(Observation));
      }
    } else if (Key == field::KernelTasks) {
      const auto *Tasks = Entry.getAsArray();
      if (!Tasks || Tasks->size() > linux_model::KernelTaskLimit)
        return invalid(field::KernelTasks);
      auto &Catalogue = Out.Tasks.emplace();
      for (const auto &Value : *Tasks) {
        const auto *Task = Value.getAsObject();
        if (!Task || Task->size() != 2 || !Task->get(field::KernelTaskID) ||
            !Task->get(field::KernelTaskGroupLeader))
          return invalid(field::KernelTasks);
        auto ID =
            process_json::integer<uint32_t>(*Task->get(field::KernelTaskID));
        auto Leader = Task->getBoolean(field::KernelTaskGroupLeader);
        if (!ID || !Leader ||
            !Catalogue.emplace(*ID, LinuxKernelTask{*Leader}).second)
          return invalid(field::KernelTasks);
      }
    } else if (Key == field::KernelIdentity) {
      // Exactly the four declared fields, each one utsname field long at
      // most, so the kernel's NUL terminator still fits.
      const auto *Fields = Entry.getAsObject();
      if (!Fields || Fields->size() != 4)
        return invalid(field::KernelIdentity);
      LinuxKernelIdentity Identity;
      for (const auto &[Name, Member] :
           {std::pair{field::KernelNodeName, &Identity.NodeName},
            std::pair{field::KernelRelease, &Identity.Release},
            std::pair{field::KernelVersion, &Identity.Version},
            std::pair{field::KernelDomainName, &Identity.DomainName}}) {
        auto Text = Fields->getString(Name);
        if (!Text || Text->size() >= linux_model::UtsFieldBytes ||
            Text->contains('\0'))
          return invalid(field::KernelIdentity);
        *Member = Text->str();
      }
      Out.Identity = std::move(Identity);
    } else if (Key == field::UnavailableSyscalls) {
      const auto *Calls = Entry.getAsArray();
      if (!Calls)
        return invalid(field::UnavailableSyscalls);
      for (const auto &Call : *Calls) {
        auto Name = Call.getAsString();
        if (!Name)
          return invalid(field::UnavailableSyscalls);
        auto Kind = unavailableCall(*Name);
        if (!Kind || !Out.UnavailableSyscalls.insert(*Kind).second)
          return invalid(field::UnavailableSyscalls);
      }
    } else {
      return invalid(Key);
    }
  }
  if (auto E = linux_model::validateKernelOptions(Out))
    return std::move(E);
  return Out;
}
} // namespace neverd::emulation
