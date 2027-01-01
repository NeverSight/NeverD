//===- LinuxKernelPrint.h - Formatting arguments in guest call order -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELPRINT_H
#define NEVERD_EMULATION_LINUXKERNELPRINT_H

#include "LinuxKernelImage.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd::emulation::linux_supervisor {
using NextWord = llvm::function_ref<llvm::Expected<uint64_t>()>;

/// Walk a variadic helper from its first named argument. On i386 this
/// skips the whole regparm bank, including for a mixed fixed/variable prefix.
class KernelVarArgs {
public:
  KernelVarArgs(ExecutionBackend &CPU, const IntegerABI &ABI, uint64_t SP)
      : CPU(CPU), ABI(ABI), SP(SP) {}
  llvm::Expected<uint64_t> operator()();

private:
  ExecutionBackend &CPU;
  const IntegerABI &ABI;
  uint64_t SP;
  unsigned Index = 0;
};

llvm::Expected<uint64_t> scanKernelInput(KernelServices &Services,
                                         ExecutionBackend &CPU,
                                         const IntegerABI &ABI);

llvm::Expected<std::string> renderFormat(KernelServices &Services,
                                         ExecutionBackend &CPU, uint64_t Format,
                                         NextWord Next);
/// Read the format pointer from the next guest argument. A full seq_file
/// skips this step, including all accesses to its variadic arguments.
llvm::Expected<std::string> renderNext(KernelServices &Services,
                                       ExecutionBackend &CPU, NextWord Next);
llvm::Expected<uint64_t> appendSeqFile(KernelServices &Services,
                                       ExecutionBackend &CPU,
                                       const IntegerABI &ABI,
                                       llvm::StringRef Name);
} // namespace neverd::emulation::linux_supervisor

#endif
