//===- MIPSPICGlobalPointer.h - Entry-relative GP facts --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Follow the PIC entry in $t9 to the linked GP and captured call slots.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_MIPS_MIPSPICGLOBALPOINTER_H
#define NEVERD_IR_LOW_MIPS_MIPSPICGLOBALPOINTER_H

#include "neverd/Common.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <optional>

namespace neverd {
struct BinaryImage;
} // namespace neverd

namespace neverd::mips {

enum class PICStatus { OK, UnmappedGOTPage };

/// Report a captured indirect target by block ID, operation index and slot
/// only when every incoming path proves the same load. StaticSlot selects
/// eligible slots. Its second argument says whether every earlier write is
/// known to stay in this frame. PreservesFrame, if supplied, licenses o32 GP
/// spill reloads across those calls. No call is reported on an unmapped
/// static GOT page.
///
/// Request a copy in Projection to apply the proven address operands. The
/// copy can replace a proven immutable GOT page with its table-relative
/// address. Keep table entry loads, link writes, delay slots and calls.
[[nodiscard]] PICStatus
analyzePICGlobalPointer(const LowFunc &Function, const BinaryImage &Image,
                        llvm::function_ref<bool(va_t, bool)> StaticSlot,
                        llvm::function_ref<bool(va_t)> PreservesFrame,
                        llvm::function_ref<void(int, size_t, va_t)> RecordCall,
                        std::optional<LowFunc> *Projection = nullptr);

} // namespace neverd::mips

#endif // NEVERD_IR_LOW_MIPS_MIPSPICGLOBALPOINTER_H
