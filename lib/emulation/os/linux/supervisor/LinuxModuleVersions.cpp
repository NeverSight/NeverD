//===- LinuxModuleVersions.cpp - Kernel module ABI versions --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Compare only the versions declared by both the module and its provider.

#include "LinuxKernelImage.h"

#include "neverd/loader/LinuxModuleImports.h"

namespace neverd::emulation::linux_supervisor {
llvm::Expected<uint64_t> checkModuleVersions(const BinaryImage &Image,
                                             const KernelProviders &Provider) {
  auto Versions =
      linuxModuleVersions(Image, limits::emulation::kLinuxKernelMaxImports);
  if (!Versions)
    return failure(llvm::toString(Versions.takeError()));
  uint64_t Checked = 0;
  for (const auto &[Name, Version] : *Versions) {
    const auto Export = Provider.Exports.find(Name);
    if (Export != Provider.Exports.end() && Export->second.Version) {
      if (*Export->second.Version != Version)
        return failure("kernel module ABI version mismatch: " + Name);
      ++Checked;
    }
  }
  return Checked;
}
} // namespace neverd::emulation::linux_supervisor
