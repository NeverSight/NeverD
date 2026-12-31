//===- AArch64PrivateRegisters.h - Register calls ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_AARCH64_AARCH64PRIVATEREGISTERS_H
#define NEVERD_LIB_IR_AARCH64_AARCH64PRIVATEREGISTERS_H

#include "neverd/Common.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/low/SourceCallOccurrence.h"

#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;
struct LowFunc;

/// A leaf takes scratch words and SIMD registers, or a caller prepares them
/// before a BL. The caller still requires an independently checked callee.
struct AArch64PrivateRegisters {
  // One basic block, split at direct calls. Only full-width vector
  // definitions prepare an input. W8 and X8 also need separate kills.
  struct Step {
    unsigned Block;
    uint32_t Killed = 0, Prepared = 0;
    va_t Target = InvalidVA, Site = InvalidVA;
    bool ReadsIncomingX8 = false;
  };

  std::shared_ptr<const std::string> Body;
  uint32_t Inputs = 0, Writes = 0;
  static constexpr uint32_t Words = (1u << 10) - 1; // W8..W17
  bool HasCall = false, VectorPair = false;
  bool isPrivateLeaf() const {
    return !HasCall && (VectorPair || (Inputs & Words));
  }
  std::optional<FixedIntegerCallArguments> Arguments;
  llvm::SmallVector<Step, 4> Steps;
};

AArch64PrivateRegisters inspectAArch64PrivateRegisters(const LowFunc &Low,
                                                       const BinaryImage &Image,
                                                       bool AsCallee);

bool bindAArch64PrivateCalls(
    const LowFunc &Low, const AArch64PrivateRegisters &Caller,
    const std::map<va_t, AArch64PrivateRegisters> &Functions,
    std::map<SourceCallOccurrenceKey, FixedIntegerCallArguments> &Sites);

} // namespace neverd

#endif // NEVERD_LIB_IR_AARCH64_AARCH64PRIVATEREGISTERS_H
