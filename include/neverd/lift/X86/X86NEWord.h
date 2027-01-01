//===- X86NEWord.h - AX results of 16-bit NE routines -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lower one NE routine's AX value on normal return. Inputs name actual
/// entry registers and words above the near or far return frame. Only
/// private stack writes are permitted. The portable carrier is internal to
/// the source pipeline and has no relationship to a segmented native ABI.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_X86_X86NEWORD_H
#define NEVERD_LIFT_X86_X86NEWORD_H

#include "neverd/ir/SourceTypeHint.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/NE/NECode.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>

namespace neverd::ne {

struct WordRoutine {
  LowFunc Function;
  SourceFunctionTypeHint Signature;
  bool FarReturn = false;
  uint16_t ParameterPopBytes = 0;
};

/// \p Code must be the listing of \p Image from the same module bytes.
/// \p Start is a module or exported entry in the indicated code segment.
llvm::Expected<WordRoutine> lowerWordRoutine(const Segment &Image,
                                             const SegmentCode &Code,
                                             llvm::ArrayRef<uint8_t> File,
                                             uint16_t Start);

} // namespace neverd::ne

#endif // NEVERD_LIFT_X86_X86NEWORD_H
