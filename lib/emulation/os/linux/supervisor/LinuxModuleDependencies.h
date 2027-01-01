//===- LinuxModuleDependencies.h - Declared module prerequisites -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_SUPERVISOR_LINUXMODULEDEPENDENCIES_H
#define NEVERD_EMULATION_OS_LINUX_SUPERVISOR_LINUXMODULEDEPENDENCIES_H

#include "neverd/loader/LinuxBoot.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <string>
#include <vector>

namespace neverd::emulation::linux_supervisor {
/// The provider owns each borrowed .modinfo view throughout the walk.
/// Lookup takes a normalized Linux module name, never a path.
using ModuleInfoLookup =
    llvm::function_ref<llvm::Expected<LinuxModuleInfo>(llvm::StringRef)>;

/// Return direct and transitive prerequisites once in dependency order.
/// No lookup or validation failure publishes a partial order.
llvm::Expected<std::vector<std::string>>
moduleDependencyOrder(const LinuxModuleInfo &Primary, ModuleInfoLookup Lookup);
} // namespace neverd::emulation::linux_supervisor
#endif
