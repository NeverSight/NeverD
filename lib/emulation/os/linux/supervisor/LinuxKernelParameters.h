//===- LinuxKernelParameters.h - Guest module parameters --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELPARAMETERS_H
#define NEVERD_EMULATION_LINUXKERNELPARAMETERS_H

#include "LinuxKernelImage.h"

namespace neverd::emulation::linux_supervisor {
/// Typed values for the primary module's standard kernel_param descriptors.
/// The module's own relocated metadata establishes the destinations.
class KernelParameters {
  struct Parameter {
    std::string Name, Type, Storage, Count;
    unsigned Width = 0;
    bool Array = false;
    std::vector<uint8_t> Bytes;
  };
  std::vector<Parameter> Values;

public:
  static llvm::Expected<KernelParameters> decode(const llvm::json::Value &Input,
                                                 bool I386);
  llvm::Expected<llvm::json::Array> apply(const modules::ModuleImage &Module,
                                          const KernelLayout &Layout,
                                          KernelServices &Services,
                                          ExecutionBackend &CPU) const;
};
} // namespace neverd::emulation::linux_supervisor
#endif
