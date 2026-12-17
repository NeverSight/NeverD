//===- CILRecovery.h - C of a CLI assembly ----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decompile the methods a CLI assembly (ECMA-335) defines to C. Each
/// method's CIL is read (loader/CIL), lowered to carrier LowIR (lift/CIL),
/// and goes through MedIR, HighIR and HighC as native code does. Methods,
/// the members of other assemblies they call and the static fields they
/// read take their types' and their own names; a method the lowering does
/// not read is left out and named, not guessed (CILRecoveredMethod::Refusal).
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_CILRECOVERY_H
#define NEVERD_PIPELINE_CILRECOVERY_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace neverd {

struct CILRecoveredMethod {
  /// Its MethodDef row (its token is 0x06000000 plus it), its C name, its
  /// type's and its own name as the assembly gives them, and the address
  /// the carrier gave it (the C's neverd.entry).
  uint32_t Row = 0;
  std::string Name;
  std::string FullName;
  va_t Entry = 0;
  /// Whether it has CIL: an abstract method, one another library
  /// implements (extern) and one the runtime provides have none.
  bool HasBody = true;
  /// Why a method with CIL is not in the C, or empty.
  std::string Refusal;
};

struct CILRecoveryResult {
  std::string Source;
  /// The methods the assembly defines, in row order.
  std::vector<CILRecoveredMethod> Methods;
};

/// The C of the CLI assembly \p File holds. Fails for a file the metadata
/// reader refuses; a method it cannot read or lower is left out of the C
/// and named in the result. The assemblies its references name are read
/// from \p ReferenceDirectories, each as `Name.dll` from the first that has
/// it: they say what another assembly's enum and class are.
llvm::Expected<CILRecoveryResult> recoverCILSource(
    llvm::ArrayRef<uint8_t> File,
    const std::vector<std::filesystem::path> &ReferenceDirectories = {});

} // namespace neverd

#endif // NEVERD_PIPELINE_CILRECOVERY_H
