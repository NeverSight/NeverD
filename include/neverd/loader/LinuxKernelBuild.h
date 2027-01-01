//===- LinuxKernelBuild.h - Linked Linux build identity -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LOADER_LINUXKERNELBUILD_H
#define NEVERD_LOADER_LINUXKERNELBUILD_H

#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;

/// Initial values in the linked UTS namespace. These can differ from a
/// running system's hostname and domain name. Android labels describe the
/// release spelling only, never the provenance of a build.
struct LinuxKernelBuild {
  std::string NodeName, Release, Version, Machine, DomainName;
  std::string AndroidBranch, KMIVersion;
  /// The initial /proc/version line, including its newline. Empty when
  /// linux_proc_banner is absent, ambiguous or has an unfamiliar format.
  std::string ProcVersion;
};

/// Require the release and version in the build banner and the initial
/// new_utsname to agree. Ambiguous, incomplete and module inputs are absent.
std::optional<LinuxKernelBuild> readLinuxKernelBuild(const BinaryImage &Image);
} // namespace neverd
#endif
