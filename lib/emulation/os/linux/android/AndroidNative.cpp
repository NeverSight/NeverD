//===- AndroidNative.cpp - Bounded Android LP64 native workloads ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "../../../runtime/RuntimeValues.h"
#include "AndroidDlfcn.h"
#include "AndroidInternal.h"
#include "AndroidLog.h"
#include "AndroidObservation.h"
#include "AndroidResolver.h"
#include "AndroidThreads.h"

#include "neverd/emulation/ExecutionSession.h"
#include "neverd/emulation/Limits.h"
#include "neverd/loader/ELF/ELFLoader.h"

#include <set>
#include <utility>

namespace neverd::emulation::android_model {
llvm::Expected<ProcessResult> runNative(const std::filesystem::path &Path,
                                        ProcessProfile Profile,
                                        const ProcessOptions &Options) {
  if (!Options.Android || !Options.Arguments.empty() ||
      !Options.Environment.empty())
    return failure(diagnostic::NativeOptions);
  const auto &Native = *Options.Android;
  const bool X64 = Profile == ProcessProfile::AndroidNativeX64;
  const auto ISA = X64 ? GuestArchitecture::X64 : GuestArchitecture::AArch64;
  const auto &Service = linux_model::serviceABI(ISA);
  const uint64_t Page = linux_model::processPageSize(Options);
  if (!linux_model::validPageSize(Page, ISA))
    return linux_model::failure(linux_model::KernelPageSize);
  const uint64_t ReturnPC = returnPC(Options);
  if (X64 && (Native.JNI || Native.JavaLibrary || !Native.DexImages.empty()))
    return failure("Android x86-64 does not model JNI or Java entry points");
  if (auto E = validateAuxiliaryVector(Native))
    return std::move(E);
  if (auto E = validateCalendar(Native))
    return std::move(E);
  if (auto E = validateDladdrObservations(Native.DladdrObservations))
    return std::move(E);
  if (Native.ResolverQueries)
    if (auto E = validateResolverQueries(*Native.ResolverQueries))
      return std::move(E);
  if (auto E = validateLogRecords(Native.LogRecords))
    return std::move(E);
  if (auto E = validateEventLogWrites(Native.EventLogWrites))
    return std::move(E);
  if (auto E = validateTextLogWrites(Native.TextLogWrites))
    return std::move(E);
  if (!Native.ThreadLimit ||
      Native.ThreadLimit > thread_model::MaximumIdentities ||
      (Native.DrainThreads && Native.ThreadLimit == 1))
    return failure(diagnostic::ThreadOptions);
  if (Native.EntrySymbol.empty() == !Native.EntryAddress.has_value() ||
      Native.EntrySymbol.find('\0') != std::string::npos)
    return failure(diagnostic::EntrySelection);
  if (!Options.Limits.Instructions || !Options.Limits.Events ||
      !Options.Limits.TimeoutMicroseconds || !Options.MemoryLimit ||
      !Options.StackSize || !Options.OutputLimit ||
      !Options.InstructionQuantum || Options.StackSize % Page ||
      Options.StackSize >= Options.MemoryLimit ||
      Options.StackSize >= linux_model::StackTop - ReturnPC ||
      Options.OutputLimit > Options.MemoryLimit ||
      Native.LoadBias < linux_model::MinimumAddress ||
      Native.LoadBias >= TLSAddress || Native.LoadBias % Page ||
      Native.TraceLimit > Options.OutputLimit / 8 ||
      Native.Arguments.size() > Options.StackSize / 8)
    return failure(diagnostic::ExecutionLimits);
  auto Budget = ExecutionBudget::create(Options.Limits);
  if (!Budget)
    return Budget.takeError();
  std::shared_ptr<ExecutionBudget> Resources(std::move(*Budget));
  uint64_t ReportSize = Native.TraceLimit * 8;
  const uint64_t CPUStateBytes =
      sizeof(uint64_t) +
      architectureRegisters(ISA).size() * sizeof(RegisterValue);
  if (Native.ObserveCPUState) {
    if (CPUStateBytes > Options.OutputLimit - ReportSize)
      return failure(diagnostic::SnapshotLimits);
    ReportSize += CPUStateBytes;
  }
  if (Native.ObserveThreadCPUStates) {
    const uint64_t Bytes = Native.ThreadLimit * (CPUStateBytes + sizeof(bool));
    if (Bytes > Options.OutputLimit - ReportSize)
      return failure(diagnostic::SnapshotLimits);
    ReportSize += Bytes;
  }
  if (Native.ThreadLimit > 1) {
    const uint64_t ThreadBytes = Native.ThreadLimit * thread_model::ReportBytes;
    if (ThreadBytes > Options.OutputLimit - ReportSize)
      return failure(diagnostic::SnapshotLimits);
    ReportSize += ThreadBytes;
  }
  auto SnapshotBytes =
      finalMemorySnapshotBytes(Native, Options.OutputLimit - ReportSize, ISA);
  if (!SnapshotBytes)
    return SnapshotBytes.takeError();
  ReportSize += *SnapshotBytes;
  if (Native.ObserveExecution) {
    auto Bytes = executionObservationBytes(
        *Native.ObserveExecution, Options.OutputLimit - ReportSize, ISA);
    if (!Bytes)
      return Bytes.takeError();
    ReportSize += *Bytes;
  }
  uint64_t SymbolCount = 0, CatalogBytes = 0;
  if (Native.LogRecords)
    for (const auto &Record : *Native.LogRecords)
      CatalogBytes += 28 + Record.Payload.size();
  if (Native.EventLogWrites)
    for (const auto &Write : *Native.EventLogWrites)
      CatalogBytes += Write.Payload.size() + sizeof(Write.Result);
  if (Native.TextLogWrites)
    for (const auto &Write : *Native.TextLogWrites)
      CatalogBytes += Write.Payload.size() + sizeof(Write.Result) +
                      sizeof(Write.ID) +
                      (Write.AsyncSafe ? sizeof(Write.OpenErrno) : 0);
  if (Native.Libraries.size() >
      ::neverd::limits::emulation::kAndroidNativeRunNativeLibrariesSizeLimit)
    return failure(diagnostic::LibraryCount);
  for (const auto &[Library, Symbols] : Native.Libraries) {
    if (Library.empty() ||
        Library.size() > ::neverd::limits::emulation::
                             kAndroidNativeRunNativeLibrarySizeLimit ||
        Library.find('\0') != std::string::npos)
      return failure(diagnostic::LibraryName);
    CatalogBytes += Library.size();
    std::set<std::string> Unique;
    for (const auto &Symbol : Symbols) {
      if (++SymbolCount > ::neverd::limits::emulation::
                              kAndroidNativeRunNativeSymbolCountLimit ||
          Symbol.empty() ||
          Symbol.size() > ::neverd::limits::emulation::
                              kAndroidNativeRunNativeSymbolSizeLimit ||
          Symbol.find('\0') != std::string::npos ||
          !Unique.insert(Symbol).second)
        return failure(diagnostic::SymbolCatalogue);
      CatalogBytes += Symbol.size();
    }
  }
  if (Native.DefaultScope) {
    if (Native.DefaultScope->size() > Native.Libraries.size())
      return failure(diagnostic::DefaultScopeSize);
    std::set<std::string> Unique;
    for (const auto &Library : *Native.DefaultScope) {
      if (!Native.Libraries.count(Library) || !Unique.insert(Library).second)
        return failure(diagnostic::DefaultScopeMembership);
      CatalogBytes += Library.size();
    }
  }
  if (CatalogBytes > Options.MemoryLimit)
    return failure(diagnostic::CatalogueMemoryLimit);
  ELFLoader Loader;
  auto Image = Loader.load(Path);
  if (!Image)
    return Image.takeError();
  auto Physical = PhysicalMemory::create(Options.MemoryLimit);
  if (!Physical)
    return Physical.takeError();
  auto Space = AddressSpace::create(*Physical, Options.MemoryLimit);
  if (!Space)
    return Space.takeError();
  auto Linked = loadImage(**Space, *Image, Options, ISA);
  if (!Linked)
    return Linked.takeError();
  auto Properties = initializeProperties(**Space, Options, *Resources);
  if (!Properties)
    return Properties.takeError();
  Linked->Properties = std::move(*Properties);
  uint64_t StackBase = linux_model::StackTop - Options.StackSize;
  if (auto E = (*Space)->map(StackBase, Options.StackSize,
                             Read | Write | UserAccessible))
    return std::move(E);
  for (const auto &Region : Native.Memory) {
    if (!Region.Size || Region.Size % Page || Region.Address % Page ||
        Region.Address < linux_model::MinimumAddress ||
        Region.Address >= TLSAddress ||
        Region.Size > TLSAddress - Region.Address ||
        Region.Bytes.size() > Region.Size)
      return failure(diagnostic::MemoryRegion);
    unsigned Permissions =
        Read | Write | UserAccessible | (Region.Executable ? Execute : 0u);
    if (auto E = (*Space)->map(Region.Address, Region.Size, Permissions))
      return std::move(E);
    if (auto E = initializeMemoryRegion(**Space, Region, *Resources))
      return std::move(E);
  }
  auto EntryReads = Native.ReadMemory;
  if (Native.ObserveExecution)
    EntryReads.insert(EntryReads.end(),
                      Native.ObserveExecution->ReadMemory.begin(),
                      Native.ObserveExecution->ReadMemory.end());
  for (const auto &Read : EntryReads) {
    if (!Read.RequireMappedAtEntry)
      continue;
    auto Accessible = (*Space)->canAccess(Read.Address, Read.Size,
                                          emulation::Read | UserAccessible);
    if (!Accessible)
      return Accessible.takeError();
    if (!*Accessible)
      return failure(diagnostic::SnapshotEntry);
  }
  auto Calls = IntegerABI::get(X64 ? IntegerCallingConvention::SysVAMD64
                                   : IntegerCallingConvention::AAPCS64);
  if (!Calls)
    return Calls.takeError();
  linux_model::MemoryLayout Layout{userLimit(ISA), Page};
  auto Backend =
      createExecutionBackend(Options.Backend,
                             X64 ? ExecutionContract::CheckedUserX64
                                 : ExecutionContract::CheckedUserAArch64,
                             *Space, ISA);
  if (!Backend)
    return Backend.takeError();
  if (auto E = Backend->CPU->writeRegister(threadPointer(ISA), {TLSAddress, 0}))
    return std::move(E);
  ProcessResult Result{Profile, ISA, Backend->Kind, Backend->Reason};
  Result.Entry = Result.PC = Linked->Entry;
  Result.InitializersEnabled = Native.Initialize;
  if (Native.EventLogWrites)
    Result.EventLogWritesConsumed = 0;
  if (Native.TextLogWrites)
    Result.TextLogWritesConsumed = 0;
  uint64_t TraceThreadID = linux_model::ThreadID;
  auto Observe = [&](uint64_t PC, uint32_t) {
    if (!Native.TraceLimit || Result.TraceTruncated)
      return;
    if (Result.Trace.size() < Native.TraceLimit) {
      if (Native.ThreadLimit > 1 &&
          (Result.TraceThreads.empty() ||
           Result.TraceThreads.back().ID != TraceThreadID)) {
        if (sizeof(NativeTraceThread) > Options.OutputLimit - ReportSize) {
          Result.TraceTruncated = true;
          return;
        }
        ReportSize += sizeof(NativeTraceThread);
        Result.TraceThreads.push_back({Result.Trace.size(), TraceThreadID});
      }
      Result.Trace.push_back(PC);
    } else
      Result.TraceTruncated = true;
  };
  auto Session =
      ExecutionSession::create(std::move(Backend->CPU), Resources, {}, Observe);
  if (!Session)
    return Session.takeError();
  auto &CPU = (*Session)->cpu();
  if (Native.ObserveExecution) {
    Result.ExecutionObservationsEnabled = true;
    std::vector<ExecutionWatch> Watches;
    for (uint64_t PC : Native.ObserveExecution->PCs)
      Watches.push_back({PC, entryAlignment(ISA)});
    if (auto E = (*Session)->watchExecution(std::move(Watches)))
      return std::move(E);
  }
  linux_model::LinuxServices Kernel(CPU, Layout, Linked->InitialBreak, Options,
                                    Result);
  GuestThreads Threads(CPU, *Calls, Options, Result, Kernel);
  if (auto E = Threads.initialize(StackBase))
    return std::move(E);
  if (auto E = Kernel.initializeProc())
    return std::move(E);
  Kernel.setTaskProvider([&] { return Threads.procTasks(); },
                         [&](uint32_t ID) { return Threads.localTask(ID); });
  Bionic LibC(CPU, Kernel, Layout, Options, Result, *Resources, *Linked,
              &Threads);
  if (auto E = LibC.initializeDex())
    return std::move(E);
  size_t NextConstructor = 0;
  uint64_t EntryReturnSP = 0;
  bool MainCall = false;
  auto Prepare = [&]() -> llvm::Error {
    std::vector<uint64_t> Arguments;
    if (NextConstructor < Linked->Constructors.size()) {
      Result.PC = Linked->Constructors[NextConstructor++];
      // An explicit empty guest process: argc=0, argv/envp each point to NULL.
      Arguments = {0, TLSAddress + 0x100, TLSAddress + 0x108};
    } else {
      MainCall = true;
      Result.PC = Linked->Entry;
      Arguments = Native.Arguments;
    }
    auto Frame = Calls->prepareCall(CPU, StackBase, Options.StackSize, ReturnPC,
                                    Arguments);
    if (!Frame)
      return Frame.takeError();
    EntryReturnSP = Frame->ReturnStackPointer;
    return CPU.writeRegister(Service.PC, {Result.PC, 0});
  };
  if (auto E = Prepare())
    return std::move(E);
  auto RuntimeFailure = [&](llvm::Error E) {
    Result.Stop = ProcessStopReason::RuntimeFailure;
    Result.Diagnostic = llvm::toString(std::move(E));
  };
  bool NeedSchedule = false;
  uint64_t QuantumRemaining = Options.InstructionQuantum;
  bool ResumeObservation = false;
  auto FinishThread = [&](uint64_t Value, uint32_t ExitStatus = 0) {
    if (!Threads.callbacks().empty()) {
      Result.Stop = ProcessStopReason::UnsupportedService;
      Result.Diagnostic = diagnostic::ThreadCallbackExit;
      return false;
    }
    auto BinderExit = LibC.binderThreadExit();
    if (!BinderExit) {
      RuntimeFailure(BinderExit.takeError());
      return false;
    }
    if (!*BinderExit)
      return false;
    if (auto E = LibC.jniThreadExit()) {
      RuntimeFailure(std::move(E));
      return false;
    }
    if (auto E = Threads.finish(Value, ExitStatus)) {
      RuntimeFailure(std::move(E));
      return false;
    }
    NeedSchedule = true;
    return true;
  };
  while (true) {
    if (Threads.enabled() && (NeedSchedule || !QuantumRemaining)) {
      auto Ready = Threads.schedule(LibC);
      if (!Ready) {
        RuntimeFailure(Ready.takeError());
        if (LibC.timedOut())
          Result.Stop = ProcessStopReason::Timeout;
        break;
      }
      if (!*Ready)
        break;
      auto PC = CPU.readRegister(Service.PC);
      if (!PC) {
        RuntimeFailure(PC.takeError());
        break;
      }
      Result.PC = (*PC)[0];
      NeedSchedule = false;
      QuantumRemaining = Options.InstructionQuantum;
    }
    if (!QuantumRemaining || (!Threads.enabled() && !ResumeObservation))
      QuantumRemaining = Options.InstructionQuantum;
    ResumeObservation = false;
    auto Delivery = Kernel.deliverSignals(Threads.id());
    if (!Delivery) {
      RuntimeFailure(Delivery.takeError());
      break;
    }
    if (!*Delivery)
      break;
    // A sigreturn can expose another pending signal before user-mode libc
    // resumes. Convert interrupted wrapper results only after that delivery
    // boundary, using the restored frame depth and PC.
    auto ResumedSignal = Threads.resumeSignal(LibC);
    if (!ResumedSignal) {
      RuntimeFailure(ResumedSignal.takeError());
      break;
    }
    if (!*ResumedSignal)
      break;
    if (auto E = Kernel.synchronizeDevices()) {
      RuntimeFailure(std::move(E));
      break;
    }
    TraceThreadID = Threads.id();
    auto &Callbacks = Threads.callbacks();
    const uint64_t Before = Resources->instructions();
    auto Exit = (*Session)->run(Result.PC, QuantumRemaining);
    QuantumRemaining -=
        std::min(QuantumRemaining, Resources->instructions() - Before);
    if (!Exit) {
      RuntimeFailure(Exit.takeError());
      break;
    }
    Result.LastCPUExit = std::move(Exit->CPU);
    auto PC = CPU.readRegister(Service.PC);
    if (!PC) {
      RuntimeFailure(PC.takeError());
      break;
    }
    Result.PC = (*PC)[0];
    if (Exit->Kind == SessionExitKind::ExecutionWatch) {
      const auto &Observation = *Native.ObserveExecution;
      if (Result.ExecutionObservations.size() == Observation.Limit) {
        Result.ExecutionObservationsTruncated = true;
        if (auto E = (*Session)->watchExecution({})) {
          RuntimeFailure(std::move(E));
          break;
        }
      } else {
        auto Captured = captureExecutionObservation(CPU, Observation, Result.PC,
                                                    Threads.id(),
                                                    Resources->instructions());
        if (!Captured) {
          RuntimeFailure(Captured.takeError());
          break;
        }
        Result.ExecutionObservations.push_back(std::move(*Captured));
      }
      // A read-only stop consumes neither a scheduling quantum nor a service
      // event. Resume the watched instruction in this same thread.
      ResumeObservation = true;
      continue;
    }
    if ((Exit->Kind == SessionExitKind::Quantum ||
         (Exit->Kind == SessionExitKind::CPU && Result.LastCPUExit &&
          Result.LastCPUExit->Kind == ExecutionExitKind::ServiceRequest)) &&
        !Kernel.clock().accountInstructions(Resources->instructions(), Result))
      break;
    if (Exit->Kind == SessionExitKind::Quantum) {
      NeedSchedule = true;
      continue;
    }
    if (Exit->Kind == SessionExitKind::InstructionLimit) {
      Result.Stop = ProcessStopReason::InstructionLimit;
      Result.Diagnostic = runtime::InstructionLimit;
      break;
    }
    if (Exit->Kind == SessionExitKind::Timeout) {
      Result.Stop = ProcessStopReason::Timeout;
      Result.Diagnostic = runtime::Timeout;
      break;
    }
    if (!Result.LastCPUExit ||
        Result.LastCPUExit->Kind != ExecutionExitKind::ServiceRequest) {
      Result.Stop = ProcessStopReason::CPUFailure;
      Result.Diagnostic = Result.LastCPUExit ? Result.LastCPUExit->Diagnostic
                                             : diagnostic::MissingCPUExit;
      break;
    }
    if (!Resources->consumeEvents()) {
      Result.Stop = ProcessStopReason::EventLimit;
      Result.Diagnostic = runtime::EventLimit;
      break;
    }
    auto Request = (*Session)->takeServiceRequest();
    if (!Request) {
      RuntimeFailure(Request.takeError());
      break;
    }
    const bool ModelRequest = Request->Kind == Service.Trap &&
                              (X64 || Request->Immediate == ModelTrap);
    if (ModelRequest && Request->PC == ReturnPC) {
      if (!Callbacks.empty()) {
        const auto Pending = Callbacks.back();
        auto SP = CPU.readRegister(Calls->info().StackPointer);
        if (!SP) {
          RuntimeFailure(SP.takeError());
          break;
        }
        if ((*SP)[0] !=
            Pending.StackPointer - Calls->info().returnAddressSize()) {
          RuntimeFailure(failure(diagnostic::CallbackStack));
          break;
        }
        // The SysV callback popped its own return slot. Restore the
        // suspended import's stack pointer before entering another callback.
        if (X64) {
          if (auto E = CPU.writeRegister(Calls->info().StackPointer,
                                         {Pending.StackPointer, 0})) {
            RuntimeFailure(std::move(E));
            break;
          }
        }
        auto RestoreLink = [&]() -> llvm::Error {
          if (X64)
            return llvm::Error::success();
          return CPU.writeRegister(Calls->info().Link, {Pending.Link, 0});
        };
        auto Value = LibC.finishCallback(Pending.Call);
        if (!Value) {
          RuntimeFailure(Value.takeError());
          if (LibC.timedOut())
            Result.Stop = ProcessStopReason::Timeout;
          break;
        }
        if (!*Value)
          break;
        if (auto *Next = std::get_if<GuestCallback>(&**Value)) {
          if (auto E = Threads.startCallback(*Next)) {
            RuntimeFailure(std::move(E));
            break;
          }
          Callbacks.back().Call = *Next;
          continue;
        }
        if (std::holds_alternative<GuestThreadWait>(**Value)) {
          if (auto E = RestoreLink()) {
            RuntimeFailure(std::move(E));
            break;
          }
          Callbacks.pop_back();
          Threads.suspend(Pending.Request, Pending.Event);
          NeedSchedule = true;
          continue;
        }
        const uint64_t Returned = std::get<uint64_t>(**Value);
        if (auto E = RestoreLink()) {
          RuntimeFailure(std::move(E));
          break;
        }
        if (auto E =
                linux_model::returnService(CPU, Pending.Request, Returned)) {
          RuntimeFailure(std::move(E));
          break;
        }
        Result.NativeCalls[Pending.Event].Result = Returned;
        Result.PC = Pending.Request.NextPC;
        Callbacks.pop_back();
        continue;
      }
      if (Threads.isEntry() && !MainCall) {
        if (auto E = Prepare()) {
          RuntimeFailure(std::move(E));
          break;
        }
        continue;
      }
      auto Value = CPU.readRegister(Calls->info().Result);
      if (!Value) {
        RuntimeFailure(Value.takeError());
        break;
      }
      const bool Entry = Threads.isEntry();
      // A child start routine's return is implicit pthread_exit(value). Its
      // stack is not a caller frame to resume; FinishThread owns completion.
      if ((X64 || Threads.enabled()) && Entry) {
        auto SP = CPU.readRegister(Calls->info().StackPointer);
        if (!SP) {
          RuntimeFailure(SP.takeError());
          break;
        }
        if ((*SP)[0] != EntryReturnSP) {
          RuntimeFailure(failure(diagnostic::ThreadStack));
          break;
        }
      }
      if (Entry)
        Result.ReturnValue = (*Value)[0];
      if (!Threads.enabled() || (Entry && !Native.DrainThreads)) {
        if (auto E = Threads.finish((*Value)[0])) {
          RuntimeFailure(std::move(E));
          break;
        }
        Result.Stop = ProcessStopReason::Returned;
        break;
      }
      if (!FinishThread((*Value)[0]))
        break;
      continue;
    }
    auto Import = Linked->Imports.find(Request->PC);
    if (ModelRequest && Import != Linked->Imports.end()) {
      NativeCallEvent Event{Request->PC, Import->second};
      if (Options.LinuxFiles && Options.LinuxFiles->IoctlTrace &&
          (Event.Name == "ioctl" || Event.Name == "syscall")) {
        // Optional call-site evidence must not change the service result.
        auto SP = CPU.readRegister(Calls->info().StackPointer);
        auto Return = SP ? Calls->readReturnAddress(CPU, (*SP)[0])
                         : llvm::Expected<uint64_t>(SP.takeError());
        if (Return)
          Event.ReturnAddress = *Return;
        else
          llvm::consumeError(Return.takeError());
      }
      if (Threads.enabled())
        Event.ThreadID = Threads.id();
      auto Provider = Linked->DynamicProviders.find(Request->PC);
      if (Provider != Linked->DynamicProviders.end())
        Event.Library = Provider->second;
      bool Failed = false;
      Event.ArgumentCount = Calls->info().Arguments.size();
      for (size_t I = 0; I < Event.ArgumentCount; ++I) {
        auto V = CPU.readRegister(Calls->info().Arguments[I]);
        if (!V) {
          RuntimeFailure(V.takeError());
          Failed = true;
          break;
        }
        Event.Arguments[I] = (*V)[0];
      }
      if (Failed)
        break;
      if (X64 && Event.Name == symbol::Syscall) {
        // API 28 syscall.S always imports the sixth kernel argument from
        // 8(%rsp). Ordinary fixed-arity calls never read a spare stack slot.
        auto SP = CPU.readRegister(Calls->info().StackPointer);
        if (!SP) {
          RuntimeFailure(SP.takeError());
          break;
        }
        auto Last = Calls->readArgument(CPU, (*SP)[0], Event.ArgumentCount);
        if (!Last) {
          RuntimeFailure(Last.takeError());
          break;
        }
        Event.Arguments[Event.ArgumentCount++] = *Last;
      }
      Result.NativeCalls.push_back(Event);
      auto Value = LibC.invoke(Result.NativeCalls.back());
      if (!Value) {
        RuntimeFailure(Value.takeError());
        if (LibC.timedOut())
          Result.Stop = ProcessStopReason::Timeout;
        break;
      }
      if (Kernel.takeSignalRestore())
        continue;
      if (!*Value && Threads.kernel() && Threads.kernel()->Exit) {
        if (!FinishThread(0, *Threads.kernel()->Exit))
          break;
        continue;
      }
      if (!*Value)
        break;
      if (std::holds_alternative<GuestAbort>(**Value)) {
        if (auto E =
                Threads.suspendAbort(*Request, Result.NativeCalls.size() - 1)) {
          RuntimeFailure(std::move(E));
          break;
        }
        continue;
      }
      if (std::holds_alternative<GuestThreadWait>(**Value)) {
        Threads.suspend(*Request, Result.NativeCalls.size() - 1);
        NeedSchedule = true;
        continue;
      }
      if (auto *Ended = std::get_if<GuestThreadExit>(&**Value)) {
        if (!FinishThread(Ended->Value))
          break;
        continue;
      }
      if (auto *Callback = std::get_if<GuestCallback>(&**Value)) {
        if (auto E = Threads.pushCallback(*Callback, *Request,
                                          Result.NativeCalls.size() - 1)) {
          RuntimeFailure(std::move(E));
          break;
        }
        continue;
      }
      uint64_t Returned = std::get<uint64_t>(**Value);
      Result.NativeCalls.back().Result = Returned;
      if (auto E = linux_model::returnService(CPU, *Request, Returned)) {
        RuntimeFailure(std::move(E));
        break;
      }
    } else {
      // Raw SVC and SYSCALL run through the Linux register contract.
      if (!X64 && Request->Immediate) {
        Result.Stop = ProcessStopReason::UnsupportedService;
        Result.Diagnostic = diagnostic::SVCImmediate;
        break;
      }
      auto Event = linux_model::readService(CPU, *Request);
      if (!Event) {
        RuntimeFailure(Event.takeError());
        break;
      }
      if (Threads.enabled())
        Event->ThreadID = Threads.id();
      Result.Services.push_back(*Event);
      auto Value = Kernel.handle(*Event, Threads.kernel());
      if (!Value) {
        RuntimeFailure(Value.takeError());
        break;
      }
      if (Kernel.takeSignalRestore())
        continue;
      if (!*Value && Threads.kernel() && Threads.kernel()->Exit) {
        if (!FinishThread(0, *Threads.kernel()->Exit))
          break;
        continue;
      }
      if (!*Value && Threads.waitKernel()) {
        Threads.suspend(*Request, Result.Services.size() - 1,
                        GuestThreads::WaitSource::KernelService);
        NeedSchedule = true;
        continue;
      }
      if (!*Value)
        break;
      Result.Services.back().Result = **Value;
      if (auto E = linux_model::returnService(CPU, *Request, **Value)) {
        RuntimeFailure(std::move(E));
        break;
      }
    }
    Result.PC = Request->NextPC;
    // Save a completed syscall or Bionic return before giving another
    // runnable thread a turn. No wait, timeout or signal restart is needed.
    if (auto *Thread = Threads.kernel();
        Thread && std::exchange(Thread->Yielded, false))
      NeedSchedule = true;
  }
  Result.Instructions = Resources->instructions();
  Result.Events = Resources->events();
  Threads.report();
  LibC.reportJNIState();
  // Guest/model reads can be prohibited after a terminal fault. Explicit
  // forensic snapshots use the existing stopped-RAM owner, without executing
  // device callbacks, changing permissions or replacing the original stop.
  const bool Failed = Result.Stop == ProcessStopReason::CPUFailure ||
                      Result.Stop == ProcessStopReason::RuntimeFailure;
  const bool CaptureFixedBacking =
      Native.ObserveMemoryAtStop || (Failed && Native.ObserveMemoryOnFailure);
  if (!CaptureFixedBacking && !Failed) {
    for (const auto &Read : Native.ReadMemory) {
      auto Access = CPU.canAccess(Read.Address, Read.Size,
                                  emulation::Read | UserAccessible);
      if (!Access) {
        RuntimeFailure(Access.takeError());
        break;
      }
      if (!*Access) {
        RuntimeFailure(failure(diagnostic::SnapshotReturn));
        break;
      }
      NativeMemorySnapshot Snapshot{Read.Address,
                                    std::vector<uint8_t>(Read.Size)};
      if (auto E = CPU.read(Read.Address, Snapshot.Bytes)) {
        RuntimeFailure(std::move(E));
        break;
      }
      Result.MemorySnapshots.push_back(std::move(Snapshot));
    }
  }
  captureStoppedMemory(CPU, Native, CaptureFixedBacking,
                       Result.MemorySnapshots);
  if (Native.ObserveCPUState) {
    auto &State = Result.CPUState.emplace();
    State.ThreadID = Threads.id();
    auto Registers = CPU.readRegisters();
    if (Registers)
      State.Registers = std::move(*Registers);
    else
      State.Diagnostic = llvm::toString(Registers.takeError());
  }
  if (Native.ObserveThreadCPUStates)
    Result.ThreadCPUStates = Threads.observeCPUStates();
  return Result;
}
} // namespace neverd::emulation::android_model
