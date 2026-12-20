//===- DmdInvoke.h - Native DMD calls from C ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// One ELF x86-64 invocation frame per DMD function. Its LSDA is shared by
/// every protected call, including calls made by a cleanup.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_DMDINVOKE_H
#define NEVERD_LIB_BACKEND_C_DMDINVOKE_H

#include "neverd/Common.h"

#include <string>

namespace llvm {
class raw_ostream;
}

namespace neverd {

struct DmdCallSites;

std::string dmdInvokeName(va_t Entry);

/// The C declaration is supplied by the caller. Only the plan's checked
/// ClassInfo symbols and generated labels occur in the assembly.
void writeDmdInvoke(llvm::raw_ostream &OS, const DmdCallSites &Plan);

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_DMDINVOKE_H
