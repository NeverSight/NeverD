//===- LLVMDivisorGuard.h - Exact integer divisor guards -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recognizes the SSA guards shared by lifted integer division projections.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_LLVMDIVISORGUARD_H
#define NEVERD_BACKEND_LLVM_LLVMDIVISORGUARD_H

#include "llvm/IR/Instructions.h"
#include "llvm/IR/PatternMatch.h"

namespace neverd {

enum class LLVMDivisorGuard { None, ZeroOnly, CoversSignedOverflow };

/// The selected divisor is one on the exceptional input(s), otherwise
/// the exact SSA value being compared. The lifter and the LLVM emitter
/// can supply separate guards, or a single combined zero/overflow test.
inline LLVMDivisorGuard classifyDivisorGuard(const llvm::Value *Numerator,
                                             const llvm::SelectInst &Choice) {
  using namespace llvm::PatternMatch;
  const auto *Base = Choice.getFalseValue();
  if (!Base->getType()->isIntegerTy() || Base->getType()->isIntegerTy(1) ||
      !match(Choice.getTrueValue(), m_One()))
    return LLVMDivisorGuard::None;
  const auto *Guard = Choice.getCondition();
  const auto Zero =
      m_c_SpecificICmp(llvm::ICmpInst::ICMP_EQ, m_Specific(Base), m_ZeroInt());
  if (match(Guard, Zero))
    return LLVMDivisorGuard::ZeroOnly;
  const auto Minimum = m_c_SpecificICmp(llvm::ICmpInst::ICMP_EQ,
                                        m_Specific(Numerator), m_SignMask());
  const auto MinusOne =
      m_c_SpecificICmp(llvm::ICmpInst::ICMP_EQ, m_Specific(Base), m_AllOnes());
  const auto Overflow = m_c_And(Minimum, MinusOne);
  if (match(Guard, Overflow) || match(Guard, m_c_Or(Zero, Overflow)))
    return LLVMDivisorGuard::CoversSignedOverflow;
  return LLVMDivisorGuard::None;
}

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_LLVMDIVISORGUARD_H
