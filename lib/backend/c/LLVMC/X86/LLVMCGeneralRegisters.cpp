//===- LLVMCGeneralRegisters.cpp - Definitions without vector registers ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Tells the x64 definitions that Clang can compile with general registers
/// alone, so that a hold in one costs no room for the vector registers
/// (X64GeneralRegisters.h).
//===----------------------------------------------------------------------===//

#include "../../X86/X64GeneralRegisters.h"
#include "../LLVMCWriter.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"

#include "llvm/IR/InstIterator.h"

namespace neverd {

llvm::StringSet<> LLVMCWriter::calledRoutines(const llvm::Function &Fn) const {
  llvm::StringSet<> Routines;
  for (const llvm::Instruction &Inst : llvm::instructions(Fn)) {
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
    if (!Call)
      continue;
    const llvm::Function *Callee = Call->getCalledFunction();
    Routines.insert(Callee ? functionIdentifier(*Callee)
                           : resolveImportCalleeName(Call->getCalledOperand()));
  }
  return Routines;
}

bool LLVMCWriter::fitsGeneralRegisters(
    const llvm::Function &Fn, llvm::ArrayRef<csyntax::Token> Tokens,
    const llvm::StringSet<> &Routines) const {
  if (Opts.TheArch != Arch::X64)
    return false;
  const auto IsScalar = [](llvm::Type *Type) {
    return !Type->isFPOrFPVectorTy() && !Type->isVectorTy();
  };
  // A routine returns a result wider than a register in XMM0 as well.
  const llvm::DataLayout &Layout = Fn.getDataLayout();
  const auto InRegister = [&](llvm::Type *Type) {
    return Type->isVoidTy() ||
           (IsScalar(Type) && Type->isSized() &&
            Layout.getTypeStoreSize(Type) <= Layout.getPointerSize());
  };
  if (!InRegister(Fn.getReturnType()) ||
      llvm::any_of(Fn.args(), [&](const llvm::Argument &Argument) {
        return !IsScalar(Argument.getType());
      }))
    return false;
  for (const llvm::Instruction &Inst : llvm::instructions(Fn)) {
    if (!IsScalar(Inst.getType()) ||
        (Inst.isIntDivRem() && !InRegister(Inst.getType())))
      return false;
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
    // An unknown value prints as no call.
    if (!Call || llvm::isa<llvm::IntrinsicInst>(Call) || Call->isInlineAsm() ||
        llvm_source_unknown::isValue(Call))
      continue;
    if (!InRegister(Call->getType()))
      return false;
  }
  return c_stub::fitsGeneralRegisters(
      Tokens, [&](llvm::StringRef Name) { return Routines.contains(Name); });
}

} // namespace neverd
