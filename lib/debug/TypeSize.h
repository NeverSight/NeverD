//===- TypeSize.h - Sizes a type can state ---------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The size debug information gives an object, as NdType counts bytes.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_TYPESIZE_H
#define NEVERD_LIB_DEBUG_TYPESIZE_H

#include <cstdint>
#include <limits>

namespace neverd {

/// \p Size as NdType::Size holds it: 0, for unknown, where it does not fit.
/// One cut to fit would say that an object ends inside itself.
inline uint16_t boundedTypeSize(uint64_t Size) {
  return Size <= std::numeric_limits<uint16_t>::max()
             ? static_cast<uint16_t>(Size)
             : 0;
}

} // namespace neverd

#endif // NEVERD_LIB_DEBUG_TYPESIZE_H
