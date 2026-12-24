//===- LLVMX86DivideError.h - The processor's divide error -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// DIV and IDIV raise the divide error where the quotient does not fit. Windows
/// hands an exception handler STATUS_INTEGER_DIVIDE_BY_ZERO for it, or
/// STATUS_INTEGER_OVERFLOW where the instruction's divisor is not zero. A trap
/// instruction in its place raises another exception, which a handler that
/// tests the code would not take. Lifted IR therefore divides once more by the
/// same divisor, with a dividend no quotient fits.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_X86_LLVMX86DIVIDEERROR_H
#define NEVERD_BACKEND_LLVM_X86_LLVMX86DIVIDEERROR_H

#include "neverd/Common.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"

namespace neverd {

inline constexpr char X86DivideErrorConstraints[] = "r,{ax},{dx},~{flags}";

/// Whether \p Format hands the divide error to handlers by the kind above.
inline bool raisesX86DivideError(Arch Target, BinaryFormat Format) {
  return Format == BinaryFormat::COFF &&
         (Target == Arch::X86 || Target == Arch::X64);
}

inline const char *x86DivideErrorAssembly(Arch Target) {
  return Target == Arch::X64 ? "divq $0" : "divl $0";
}

/// The divide error of a division by \p Divisor. The caller ends the block.
inline llvm::CallInst *createX86DivideError(llvm::IRBuilder<> &Builder,
                                            llvm::Value *Divisor, Arch Target) {
  auto *Word =
      Target == Arch::X64 ? Builder.getInt64Ty() : Builder.getInt32Ty();
  auto *Type =
      llvm::FunctionType::get(Builder.getVoidTy(), {Word, Word, Word}, false);
  auto *Ones = llvm::ConstantInt::getAllOnesValue(Word);
  auto *Divide = llvm::InlineAsm::get(Type, x86DivideErrorAssembly(Target),
                                      X86DivideErrorConstraints,
                                      /*hasSideEffects=*/true);
  auto *Call = Builder.CreateCall(
      Divide, {Builder.CreateZExt(Divisor, Word), Ones, Ones});
  Call->setDoesNotReturn();
  return Call;
}

/// The divisor of \p Call, null where it is not createX86DivideError's.
inline const llvm::Value *x86DivideErrorDivisor(const llvm::CallBase &Call,
                                                Arch Target) {
  const auto *Divide = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if ((Target != Arch::X86 && Target != Arch::X64) || !Divide ||
      Divide->getAsmString() != x86DivideErrorAssembly(Target) ||
      Divide->getConstraintString() != X86DivideErrorConstraints ||
      !Divide->hasSideEffects() || !Call.doesNotReturn() ||
      Call.arg_size() != 3)
    return nullptr;
  const auto AllOnes = [&](unsigned Argument) {
    const auto *Value =
        llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(Argument));
    return Value && Value->isMinusOne();
  };
  return AllOnes(1) && AllOnes(2) ? Call.getArgOperand(0) : nullptr;
}

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_X86_LLVMX86DIVIDEERROR_H
