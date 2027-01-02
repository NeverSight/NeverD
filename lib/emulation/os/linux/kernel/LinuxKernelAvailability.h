//===- LinuxKernelAvailability.h - Explicit absent interfaces ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELAVAILABILITY_H
#define NEVERD_EMULATION_LINUXKERNELAVAILABILITY_H
#include "LinuxKernel.h"
namespace neverd::emulation::linux_model {
enum class IOVectorImportKind { CopyAll, SingleBuffer };
enum class FutexABI { Classic, WaitV, Futex2, Futex2Placement };
enum class StatusNullPath { Fault, EmptyFD, EmptyFDWithNoFollow };
struct GKIRules {
  uint32_t PidFDFlags;
  IOVectorImportKind IOVectorImport;
  uint32_t PidFDNonLeaderError;
  LinuxXAttrQueryImport XAttrQueryImport;
  bool EventFDExactWrite;
  bool DescriptorQueries;
  // A zero value means this release predates pidfd signal scopes.
  int32_t PidFDSelfGroup;
  FutexABI Futex;
  bool IOVectorModeFirst;
  bool TimerFDReadIter;
  bool EpollPwait2;
  StatusNullPath NullStatus;
  bool SchedExt;
  bool ExtendedRseq;
  bool MemFDExec;
  bool RejectDirectoryCreate;
  bool StripNonotify;
  bool NoAppend;
  bool FchmodAt2;
};
const GKIRules *gkiRules(AndroidGKIKernel Kernel);
std::optional<uint32_t> rseqAuxValue(const LinuxKernelOptions &Kernel,
                                     uint64_t Type);
std::optional<bool> eventFDExactWrite(const LinuxKernelOptions &Options);
std::optional<LinuxXAttrQueryImport>
xattrQueryImport(const LinuxKernelOptions &Options);
llvm::Error validateKernelOptions(const LinuxKernelOptions &Options);
llvm::Error validateKernelPageInputs(const ProcessOptions &Options);
llvm::Error validateKernelTaskInputs(const ProcessOptions &Options);
bool unavailableKernelService(ServiceKind Kind,
                              const std::optional<LinuxKernelOptions> &Options);
} // namespace neverd::emulation::linux_model
#endif
