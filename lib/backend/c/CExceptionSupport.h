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

namespace neverd {

/// Whether the support library implements neverd_eh_invoke for C built for
/// \p Target in \p Format: the x86-64 System V and AArch64 ABIs on ELF and
/// Mach-O. C for another target keeps its landing pads as it printed them
/// before, since nothing would implement the calls into them.
inline bool hasCExceptionSupport(Arch Target, BinaryFormat Format) {
  return (Target == Arch::X64 || Target == Arch::AArch64) &&
         (Format == BinaryFormat::ELF || Format == BinaryFormat::MachO);
}

} // namespace neverd

#endif
