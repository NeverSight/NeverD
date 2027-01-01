//===- UnsignedBounds.h - Width-aware integer bounds -------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Conservative upper endpoints for unsigned machine integers in [0, Max].
/// The caller supplies the result mask and validates shift counts. A possible
/// wrap loses the bound. These facts alone never establish an object extent.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_UNSIGNEDBOUNDS_H
#define NEVERD_IR_UNSIGNEDBOUNDS_H

#include "neverd/ir/NdOps.h"

#include "llvm/ADT/bit.h"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace neverd {

inline bool unsignedScaleFits(uint64_t Base, uint64_t Index, uint64_t Scale,
                              uint64_t Mask) {
  return Base <= Mask && (!Scale || Index <= (Mask - Base) / Scale);
}

inline std::optional<uint64_t> unsignedBinaryUpperBound(NdOp Op, uint64_t Left,
                                                        uint64_t Right,
                                                        uint64_t Mask) {
  switch (Op) {
  case NdOp::INT_AND:
    return std::min(Left, Right);
  case NdOp::INT_ADD:
    return unsignedScaleFits(Left, Right, 1, Mask) ? Left + Right : Mask;
  case NdOp::INT_MULT:
    return unsignedScaleFits(0, Left, Right, Mask) ? Left * Right : Mask;
  case NdOp::INT_SUB:
    return Mask;
  case NdOp::INT_OR:
  case NdOp::INT_XOR: {
    // Upper endpoints are not known-one bits. Cover every bit that can
    // occur anywhere in either input interval.
    const uint64_t Bits = Left | Right;
    return Bits ? UINT64_MAX >> llvm::countl_zero(Bits) : 0;
  }
  case NdOp::INT_LEFT:
    return Left <= (Mask >> Right) ? Left << Right : Mask;
  case NdOp::INT_RIGHT:
    return Left >> Right;
  default:
    return std::nullopt;
  }
}

} // namespace neverd

#endif // NEVERD_IR_UNSIGNEDBOUNDS_H
