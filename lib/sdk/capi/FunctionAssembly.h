//===- FunctionAssembly.h - Assembly-only source pages ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_FUNCTIONASSEMBLY_H
#define NEVERD_SDK_CAPI_FUNCTIONASSEMBLY_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <optional>

namespace neverd {
enum class SourceDialect : uint8_t;
struct PipelineFunctionAudit;

namespace sdk {
struct Session;

/// Assembly is an inspection view. Only instruction rows carry addresses;
/// neither the wrapper nor any row claims a LowIR operation or editable C.
struct AssemblyRow {
  std::optional<va_t> Address;
  llvm::StringRef Label = {};
  va_t LabelAddress = InvalidVA;
};
using AssemblySink = llvm::function_ref<void(llvm::StringRef, AssemblyRow)>;
void emitFunctionAssembly(Session &S, va_t Entry, SourceDialect Language,
                          bool ATT, llvm::StringRef Signature,
                          const PipelineFunctionAudit *Partial,
                          AssemblySink Emit);

} // namespace sdk
} // namespace neverd

#endif // NEVERD_SDK_CAPI_FUNCTIONASSEMBLY_H
