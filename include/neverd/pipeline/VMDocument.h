//===- VMDocument.h - Read-only VM document evidence -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Observe validated instructions and the C emitter's definition boundaries
/// in the same recovery. The observers are synchronous; a rejected inventory
/// or body stops this request without changing ordinary source recovery.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_VMDOCUMENT_H
#define NEVERD_PIPELINE_VMDOCUMENT_H

#include "neverd/ir/high/HighSourceMap.h"
#include "neverd/loader/VMInstructionBudget.h"
#include "neverd/pipeline/CILRecovery.h"
#include "neverd/pipeline/WasmRecovery.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/Error.h"

#include <cstddef>
#include <cstdint>

namespace neverd {
struct CSourceMap;
namespace wasm {
struct FunctionCode;
}
namespace cil {
struct MethodCode;
}

template <class Code> struct VMDocumentView {
  CSourceMap &Sources;
  HighSourceMap &Observations;
  VMInstructionBudget &Budget;
  llvm::function_ref<bool()> Cancelled;
  llvm::function_ref<llvm::Error(size_t)> Begin;
  llvm::function_ref<void(const Code &)> Decoded;
};

llvm::Expected<WasmRecoveryResult>
recoverWasmDocument(llvm::ArrayRef<uint8_t> File,
                    const VMDocumentView<wasm::FunctionCode> &View);

llvm::Expected<CILRecoveryResult>
recoverCILDocument(llvm::ArrayRef<uint8_t> File,
                   const VMDocumentView<cil::MethodCode> &View);

} // namespace neverd

#endif // NEVERD_PIPELINE_VMDOCUMENT_H
