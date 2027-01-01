//===- ConstantCodeSlots.h - Pointers no run changes ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Names the function a pointer slot of an image holds throughout a run.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_CONSTANTCODESLOTS_H
#define NEVERD_LOADER_CONSTANTCODESLOTS_H

#include "neverd/Common.h"

#include <optional>

namespace neverd {
struct BinaryImage;

/// The function of \p Image that a call through the pointer slot at \p Slot
/// always reaches: `static int (*const step)(int) = next;`.  It is the one
/// BinaryImage::ConstantCodeSlots lists for the slot, or the one a relocation
/// starts the slot at, or in an image that runs where it is linked the one
/// the slot's word names, where memory nothing writes once the loader is done
/// holds it.  None for a slot the loader fills with a routine of its own
/// choice (an import's, an indirect function's, one the load configuration
/// names), nor where the word names no function entry.
std::optional<va_t> constantCodeSlotTarget(const BinaryImage &Image, va_t Slot);

} // namespace neverd

#endif // NEVERD_LOADER_CONSTANTCODESLOTS_H
