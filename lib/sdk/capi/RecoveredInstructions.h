//===- RecoveredInstructions.h - Physical instruction starts ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_RECOVEREDINSTRUCTIONS_H
#define NEVERD_SDK_CAPI_RECOVEREDINSTRUCTIONS_H

#include "neverd/Common.h"

#include "llvm/ADT/SmallVector.h"

namespace neverd {
struct DecodedInsn;
struct LowFunc;
struct LowInstructionBoundary;

namespace sdk {
struct Session;

struct PhysicalInstruction {
  va_t Address;
  const LowInstructionBoundary *Owner;
  uint16_t Size;
};

/// In address order, including delay slots but not synthetic tail calls.
llvm::SmallVector<PhysicalInstruction, 32>
recoveredInstructions(const LowFunc &Function, va_t FirstAddress);

/// A delay slot shares the head's boundary but not its branch operand.
bool isDirectBranchHead(va_t Address, const LowInstructionBoundary &Boundary);

const uint8_t *decodeRecoveredInstruction(Session &S, va_t Address,
                                          uint16_t Size, InstructionMode Mode,
                                          DecodedInsn &Instruction);

} // namespace sdk
} // namespace neverd

#endif // NEVERD_SDK_CAPI_RECOVEREDINSTRUCTIONS_H
