//===- LinuxCallDeclaration.h - Kernel calls ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share call and address-taking evidence for an omitted kernel routine.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_AARCH64_LINUXCALLDECLARATION_H
#define NEVERD_BACKEND_LLVM_AARCH64_LINUXCALLDECLARATION_H

#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/IR/Function.h"

namespace neverd {

/// A fixed source declaration belongs to the address the call names, not
/// to another function with the same spelling or to a mutable pointer slot.
inline const SourceFunctionTypeHint *
aarch64LinuxDirectDeclaration(const MedCallInfo &Call, va_t Entry) {
  const auto &Hint = Call.SourceCallHint;
  if (!Hint || Call.IsIndirect ||
      Hint->CallKind != SourceCallTypeHint::Kind::Native ||
      Hint->TargetAddress != Entry || Hint->TargetName.empty() ||
      Hint->Signature.Origin !=
          SourceFunctionTypeHint::OriginKind::ExplicitSource ||
      !Hint->Signature.HasExplicitABI || Hint->AnalystFixedCount >= 0)
    return nullptr;
  return &Hint->Signature;
}

inline void
setAArch64LinuxDeclarationTypes(llvm::Function &Declaration,
                                const SourceFunctionTypeHint &Signature,
                                llvm::ArrayRef<SourceABIParameter> Bindings) {
  const auto &Result = Signature.ReturnType;
  if (Result->Kind == NdTypeKind::Int && Result->IsSigned)
    Declaration.addFnAttr(LLVMSourceSignedResult);
  for (auto &Argument : Declaration.args())
    writeLLVMSourceScalarParameter(Argument,
                                   Bindings[Argument.getArgNo()].Type);
}

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_AARCH64_LINUXCALLDECLARATION_H
