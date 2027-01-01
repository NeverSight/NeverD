//===- LinuxProcess.cpp - Bounded ELF user process execution -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxProcess.h"

#include "../../../core/ExecutionDeadline.h"
#include "../../../runtime/RuntimeValues.h"
#include "../kernel/LinuxServices.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/ExecutionSession.h"
#include "neverd/emulation/ImageMapping.h"
#include "neverd/loader/ELF/ELFLoader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/MemoryBuffer.h"

namespace neverd::emulation::linux_model {
namespace {
// The interpreter PT_INTERP names, from the declared catalogue and never a
// host path. load_elf_binary maps it apart from the program and enters it,
// passing its load bias as AT_BASE; it loads everything else itself. The
// bias is the first mmap address, aligned for its segments: a deterministic
// placement policy, not ASLR.
llvm::Expected<std::unique_ptr<BinaryImage>>
interpreterImage(const ProcessLayout &Program, const ProcessOptions &Options) {
  if (!Options.LinuxFiles)
    return failure(InterpreterMissing);
  auto File = Options.LinuxFiles->Files.find(Program.Interpreter);
  if (File == Options.LinuxFiles->Files.end())
    return failure(InterpreterMissing);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(llvm::MemoryBufferRef(
      llvm::toStringRef(File->second), Program.Interpreter));
  if (!Image)
    return Image.takeError();
  auto Layout = processLayout(*Image, Program.Memory.PageSize);
  if (!Layout)
    return Layout.takeError();
  if (Layout->Architecture != Program.Architecture ||
      !Layout->Interpreter.empty() ||
      Image->ELFMetadata->Type != llvm::ELF::ET_DYN)
    return failure(InterpreterImage);
  return std::make_unique<BinaryImage>(std::move(*Image));
}
} // namespace

llvm::Expected<ProcessResult> runProcess(const std::filesystem::path &Path,
                                         const ProcessOptions &Options) {
  if (Options.Android)
    return failure(AndroidOptions);
  if (!Options.Limits.Instructions || !Options.Limits.Events ||
      !Options.Limits.TimeoutMicroseconds || !Options.MemoryLimit ||
      !Options.StackSize || !Options.OutputLimit ||
      !Options.InstructionQuantum || Options.StackSize >= Options.MemoryLimit ||
      Options.StackSize > StackTop || Options.OutputLimit > Options.MemoryLimit)
    return failure(Limits);
  // Validate finite wall-clock representation before reading an input image.
  auto ValidBudget = makeExecutionDeadline(Options.Limits.TimeoutMicroseconds);
  if (!ValidBudget)
    return ValidBudget.takeError();
  ELFLoader Loader;
  auto Image = Loader.load(Path);
  if (!Image)
    return Image.takeError();
  auto Layout = processLayout(*Image, processPageSize(Options));
  if (!Layout)
    return Layout.takeError();
  const auto Contract = Layout->Architecture == GuestArchitecture::X64
                            ? ExecutionContract::CheckedUserX64
                            : ExecutionContract::CheckedUserAArch64;
  if (Options.Contract && *Options.Contract != Contract)
    return failure(ProcessContract);
  if (Options.StackSize % Layout->Memory.PageSize ||
      Options.Arguments.size() >
          Options.StackSize / Layout->Calls.info().WordSize ||
      Options.Environment.size() >
          Options.StackSize / Layout->Calls.info().WordSize)
    return failure(Limits);
  auto Physical = PhysicalMemory::create(Options.MemoryLimit);
  if (!Physical)
    return Physical.takeError();
  auto Space = AddressSpace::create(*Physical, Options.MemoryLimit);
  if (!Space)
    return Space.takeError();
  auto Plan = ImageMappingPlan::create(
      *Image, Layout->LoadBias, Layout->Memory.PageSize,
      Options.MemoryLimit - Options.StackSize, true,
      ImagePagePadding::FilePages, ImageByteSource::OriginalFile);
  if (!Plan)
    return Plan.takeError();
  const uint64_t StackBase = StackTop - Options.StackSize;
  uint64_t InitialBreak = MinimumAddress;
  // Setup uses a private, unpublished address space. Any failure destroys the
  // whole tentative process, so no running CPU can observe partial loading.
  auto MapRegions = [&](const ImageMappingPlan &Mapped) -> llvm::Error {
    for (const auto &Region : Mapped.Regions) {
      const uint64_t End = Region.Address + Region.Bytes.size();
      if (Region.Address < MinimumAddress || End > Layout->Memory.UserLimit ||
          (Region.Address < StackTop + Layout->Memory.PageSize &&
           End > StackBase - Layout->Memory.PageSize))
        return failure(AddressRange);
      if (auto E =
              (*Space)->map(Region.Address, Region.Bytes.size(), Read | Write))
        return E;
      if (auto E = (*Space)->write(Region.Address, Region.Bytes))
        return E;
      if (auto E = (*Space)->protect(Region.Address, Region.Bytes.size(),
                                     Region.Permissions))
        return E;
    }
    return llvm::Error::success();
  };
  // The program break follows the program, not its interpreter.
  for (const auto &Region : Plan->Regions)
    InitialBreak = std::max(InitialBreak, Region.Address + Region.Bytes.size());
  if (auto E = MapRegions(*Plan))
    return std::move(E);
  uint64_t InterpreterBase = 0, EntryPC = Plan->Entry;
  if (!Layout->Interpreter.empty()) {
    auto Interpreter = interpreterImage(*Layout, Options);
    if (!Interpreter)
      return Interpreter.takeError();
    uint64_t Alignment = Layout->Memory.PageSize;
    for (const auto &Header : (*Interpreter)->ELFMetadata->ProgramHeaders)
      if (Header.Type == llvm::ELF::PT_LOAD)
        Alignment = std::max(Alignment, Header.Alignment);
    InterpreterBase = (MmapBase + Alignment - 1) & ~(Alignment - 1);
    auto Mapped = ImageMappingPlan::create(
        **Interpreter, InterpreterBase, Layout->Memory.PageSize,
        Options.MemoryLimit - Options.StackSize, true,
        ImagePagePadding::FilePages, ImageByteSource::OriginalFile);
    if (!Mapped)
      return Mapped.takeError();
    if (auto E = MapRegions(*Mapped))
      return std::move(E);
    EntryPC = Mapped->Entry;
  }
  auto Entry = (*Space)->canAccess(EntryPC, 1, Execute | UserAccessible);
  if (!Entry)
    return Entry.takeError();
  if (!*Entry)
    return failure(linux_model::Entry);
  const unsigned StackPermissions =
      Read | Write | UserAccessible | (Layout->ExecutableStack ? Execute : 0u);
  if (auto E = (*Space)->map(StackBase, Options.StackSize, StackPermissions))
    return std::move(E);
  auto SP = prepareStack(**Space, *Image, *Layout, Options,
                         Path.filename().string(), InterpreterBase);
  if (!SP)
    return SP.takeError();
  auto Backend = createExecutionBackend(Options.Backend, Contract, *Space,
                                        Layout->Architecture);
  if (!Backend)
    return Backend.takeError();
  const auto &ABI = serviceABI(Layout->Architecture);
  if (auto E = Backend->CPU->writeRegister(ABI.StackPointer, {*SP, 0}))
    return std::move(E);
  if (auto E = Backend->CPU->writeRegister(ABI.PC, {EntryPC, 0}))
    return std::move(E);
  auto Budget = ExecutionBudget::create(Options.Limits);
  if (!Budget)
    return Budget.takeError();
  std::shared_ptr<ExecutionBudget> Resources(std::move(*Budget));
  auto Session = ExecutionSession::create(std::move(Backend->CPU), Resources);
  if (!Session)
    return Session.takeError();
  auto &CPU = (*Session)->cpu();
  ProcessResult Result{ProcessProfile::LinuxELF64, Layout->Architecture,
                       Backend->Kind, Backend->Reason};
  LinuxServices Kernel(CPU, Layout->Memory, InitialBreak, Options, Result,
                       Image->InputFileSHA256);
  if (auto E = Kernel.initializeProc())
    return std::move(E);
  Result.Entry = Result.PC = EntryPC;
  auto RuntimeFailure = [&](llvm::Error E) {
    Result.Stop = ProcessStopReason::RuntimeFailure;
    Result.Diagnostic = llvm::toString(std::move(E));
  };
  while (true) {
    auto Delivery = Kernel.deliverSignals();
    if (!Delivery) {
      RuntimeFailure(Delivery.takeError());
      break;
    }
    if (!*Delivery)
      break;
    if (auto E = Kernel.synchronizeDevices()) {
      RuntimeFailure(std::move(E));
      break;
    }
    auto Exit = (*Session)->run(Result.PC, Options.InstructionQuantum);
    if (!Exit) {
      RuntimeFailure(Exit.takeError());
      break;
    }
    Result.LastCPUExit = std::move(Exit->CPU);
    auto PC = CPU.readRegister(ABI.PC);
    if (PC)
      Result.PC = (*PC)[0];
    else {
      RuntimeFailure(PC.takeError());
      break;
    }
    if ((Exit->Kind == SessionExitKind::Quantum ||
         (Exit->Kind == SessionExitKind::CPU && Result.LastCPUExit &&
          Result.LastCPUExit->Kind == ExecutionExitKind::ServiceRequest)) &&
        !Kernel.clock().accountInstructions(Resources->instructions(), Result))
      break;
    if (Exit->Kind == SessionExitKind::Quantum)
      continue;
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
      Result.Diagnostic =
          Result.LastCPUExit && !Result.LastCPUExit->Diagnostic.empty()
              ? Result.LastCPUExit->Diagnostic
              : UnexpectedExit;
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
    auto Event = readService(CPU, *Request);
    if (!Event) {
      RuntimeFailure(Event.takeError());
      break;
    }
    Result.Services.push_back(*Event);
    auto Returned = Kernel.handle(*Event);
    if (!Returned) {
      RuntimeFailure(Returned.takeError());
      break;
    }
    if (Kernel.takeSignalRestore())
      continue;
    auto Value = *Returned;
    if (!Value)
      break;
    Result.Services.back().Result = *Value;
    if (auto E = returnService(CPU, *Request, *Value)) {
      RuntimeFailure(std::move(E));
      break;
    }
    Result.PC = Request->NextPC;
  }
  Result.Instructions = Resources->instructions();
  Result.Events = Resources->events();
  return Result;
}
} // namespace neverd::emulation::linux_model
