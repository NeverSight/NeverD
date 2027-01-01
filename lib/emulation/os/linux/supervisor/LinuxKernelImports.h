//===- LinuxKernelImports.h - Standalone module input pages -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELIMPORTS_H
#define NEVERD_EMULATION_LINUXKERNELIMPORTS_H

#include "LinuxKernelImage.h"

#include "llvm/Support/JSON.h"

namespace neverd::emulation::linux_supervisor {
struct KernelImports {
  llvm::StringMap<KernelImport> Declarations;
  std::map<std::string, std::vector<uint8_t>> Pages;
  uint64_t MappedBytes = 0;
  void shareWith(KernelProviders &Providers) const;
};

/// Select private heap services per module without changing kernel exports.
struct LinkedHeapImports {
  llvm::StringMap<llvm::StringMap<KernelImport>> Modules;
  llvm::Error decode(const llvm::json::Value &V, llvm::StringRef Primary,
                     llvm::ArrayRef<std::string> Dependencies, bool HasCaches);
  llvm::Error checkProvider(const KernelLayout &Kernel) const;
};

llvm::Error decodeKernelPages(const llvm::json::Value &Value,
                              llvm::StringRef Key, uint64_t MaxBytes,
                              std::vector<uint8_t> &Pages,
                              KernelImport *Data = nullptr);
llvm::Error decodeKernelImports(const llvm::json::Object &O,
                                KernelImports &Imports, uint64_t PerCPUSize,
                                bool I386);
} // namespace neverd::emulation::linux_supervisor

#endif
