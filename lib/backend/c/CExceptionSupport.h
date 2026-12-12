//===- CExceptionSupport.h - Targets of the C exception support -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Where the C exception support library (resources/c-support) implements
/// neverd_eh_invoke, which C that enters landing pads calls.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CEXCEPTIONSUPPORT_H
#define NEVERD_LIB_BACKEND_C_CEXCEPTIONSUPPORT_H

#include "neverd/Common.h"
#include "neverd/backend/c/CEmitterOptions.h"

#include <set>
#include <string>

namespace neverd {

/// Whether the support library implements neverd_eh_invoke for C built for
/// \p Target in \p Format: the x86-64 System V and AArch64 ABIs on ELF and
/// Mach-O. C for another target keeps its landing pads as it printed them
/// before, since nothing would implement the calls into them.
inline bool hasCExceptionSupport(Arch Target, BinaryFormat Format) {
  return (Target == Arch::X64 || Target == Arch::AArch64) &&
         (Format == BinaryFormat::ELF || Format == BinaryFormat::MachO);
}

/// Whether the support library implements neverd_eh_msvc_invoke and
/// neverd_eh_msvc_throw_info for C built for \p Target in \p Format: x64 or
/// ARM64 Windows, whose Microsoft C++ runtime (vcruntime) the C links with.
inline bool hasMsvcCExceptionSupport(Arch Target, BinaryFormat Format) {
  return (Target == Arch::X64 || Target == Arch::AArch64) &&
         Format == BinaryFormat::COFF;
}

/// The support library's files that C calling into it, built for \p Target
/// in \p Format, links with: the interface, the routines built against the
/// program's C++ runtime, and the target's trampoline.
inline std::set<std::string> cExceptionSupportFiles(Arch Target,
                                                    BinaryFormat Format) {
  if (hasMsvcCExceptionSupport(Target, Format))
    return {"neverd_eh_msvc.h", "neverd_eh_msvc.c",
            Target == Arch::AArch64 ? "neverd_eh_msvc_aarch64.S"
                                    : "neverd_eh_msvc_x86_64.S"};
  return {"neverd_eh.h", "neverd_eh_itanium.cpp",
          Target == Arch::AArch64 ? "neverd_eh_aarch64.S"
                                  : "neverd_eh_x86_64.S"};
}

/// The support library's files that C translated from Go functions calls
/// in place of the runtime's panic, defer and recover entries: the interface
/// and the goroutine state, built with C11, and with POSIX threads where the
/// system has them.
inline std::set<std::string> goExceptionSupportFiles() {
  return {"neverd_go.h", "neverd_go.c"};
}

/// Records in \p Opts that the unit calls the support library's Go routines.
inline void noteGoExceptionSupport(const CEmitterOptions &Opts) {
  if (Opts.SupportFiles)
    for (const std::string &File : goExceptionSupportFiles())
      Opts.SupportFiles->insert(File);
}

/// Records in \p Opts that the unit calls into the support library.
inline void noteCExceptionSupport(const CEmitterOptions &Opts) {
  if (Opts.SupportFiles)
    for (const std::string &File :
         cExceptionSupportFiles(Opts.TheArch, Opts.Format))
      Opts.SupportFiles->insert(File);
}

/// The support library's files that C translated for AArch64 links with
/// where a call hands its callee result storage in X8, or a function takes
/// it there (neverd_aarch64_call_with_result, resources/c-support/
/// neverd_abi.h).
inline std::set<std::string> aarch64ResultSupportFiles() {
  return {"neverd_abi.h", "neverd_abi_aarch64.S"};
}

/// Records in \p Opts that the unit calls neverd_aarch64_call_with_result.
inline void noteAArch64ResultSupport(const CEmitterOptions &Opts) {
  if (Opts.SupportFiles)
    for (const std::string &File : aarch64ResultSupportFiles())
      Opts.SupportFiles->insert(File);
}

} // namespace neverd

#endif
