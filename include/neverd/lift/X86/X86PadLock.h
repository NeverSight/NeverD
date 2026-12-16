//===- X86PadLock.h - x86 PadLock lifting refusal -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Distinguish a decoded PadLock operation with unknown data effects from
/// an instruction whose control transfer is unknown.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_X86_X86PADLOCK_H
#define NEVERD_LIFT_X86_X86PADLOCK_H

#include "neverd/decode/Decoder.h"

namespace neverd {

struct UnliftedPadLock final : UnliftedInstruction {
  using UnliftedInstruction::UnliftedInstruction;
};

} // namespace neverd

#endif // NEVERD_LIFT_X86_X86PADLOCK_H
