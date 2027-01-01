//===- ARM7Address.h - ARM7TDMI device address facts -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bound a possible device access without replacing its runtime address.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_ARM7ADDRESS_H
#define NEVERD_IR_LOW_ARM7ADDRESS_H

#include "neverd/ir/Limits.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/APInt.h"
#include "llvm/Support/KnownBits.h"

#include <cstdint>

namespace neverd::arm7 {

inline llvm::KnownBits constantAddress(uint32_t Bits) {
  return llvm::KnownBits::makeConstant(llvm::APInt(32, Bits));
}

/// The two evaluators supply the reaching definitions from their own
/// graphs. Charge both inputs against the caller's single traversal budget.
template <typename Reader>
llvm::KnownBits addressOperation(NdOp Code, Reader Read) {
  if (Code != NdOp::INT_ADD && Code != NdOp::INT_SUB && Code != NdOp::INT_AND &&
      Code != NdOp::INT_OR && Code != NdOp::INT_LEFT && Code != NdOp::INT_RIGHT)
    return llvm::KnownBits(32);
  const auto LHS = Read(0);
  const auto RHS = Read(1);
  if (Code == NdOp::INT_AND)
    return LHS & RHS;
  if (Code == NdOp::INT_OR)
    return LHS | RHS;
  if (Code == NdOp::INT_LEFT || Code == NdOp::INT_RIGHT) {
    if (!RHS.isConstant() || RHS.getConstant().uge(LHS.getBitWidth()))
      return llvm::KnownBits(32);
    return Code == NdOp::INT_LEFT ? llvm::KnownBits::shl(LHS, RHS)
                                  : llvm::KnownBits::lshr(LHS, RHS);
  }
  return llvm::KnownBits::computeForAddSub(Code == NdOp::INT_ADD, /*NSW=*/false,
                                           /*NUW=*/false, LHS, RHS);
}

/// The high byte selects a GBA memory region. Alignment alone cannot prove
/// that region for an unknown pointer. Within a known region, any overlap
/// with a device keeps the operation observable, even for a mixed ROM/GPIO
/// interval. Only a singleton can supply a constant address.
inline bool mayTouchDevice(const BinaryImage &Image,
                           const llvm::KnownBits &Address, unsigned Width) {
  const uint64_t First = Address.getMinValue().getZExtValue();
  const uint64_t Last = Address.getMaxValue().getZExtValue();
  constexpr unsigned Shift = limits::ir::kARM7RegionOffsetBits;
  return Width && (First >> Shift) == (Last >> Shift) &&
         Image.mayAccessDeviceMemory(First, Last - First + Width);
}

} // namespace neverd::arm7

#endif // NEVERD_IR_LOW_ARM7ADDRESS_H
