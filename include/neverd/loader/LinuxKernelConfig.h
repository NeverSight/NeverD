//===- LinuxKernelConfig.h - Embedded kernel configuration -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the built-in IKCONFIG from a recognized kernel or its configs.ko.
/// This is a metadata query and does not select the process syscall profile.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_LINUXKERNELCONFIG_H
#define NEVERD_LOADER_LINUXKERNELCONFIG_H

#include "llvm/ADT/StringMap.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;
struct LinuxKernelConfig {
  /// Offset in the decoded Image or ELF, excluding the IKCFG_ST marker.
  uint64_t GzipOffset = 0, GzipSize = 0;
  std::string Text;
  /// Preserve raw values (including quoted strings). Only an explicit
  /// "# CONFIG_... is not set" record yields a disabled option here.
  llvm::StringMap<std::string> Options;
};

/// No value means no embedded evidence. A damaged or ambiguous record is an
/// error for this query only. Loading and decompilation do not call it.
llvm::Expected<std::optional<LinuxKernelConfig>>
readLinuxKernelConfig(const BinaryImage &Image);
} // namespace neverd
#endif // NEVERD_LOADER_LINUXKERNELCONFIG_H
