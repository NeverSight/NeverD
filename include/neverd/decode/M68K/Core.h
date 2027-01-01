//===- Core.h - Motorola 68000 family processor models ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Processor model shared by physical decoding and instruction lifting.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_M68K_CORE_H
#define NEVERD_DECODE_M68K_CORE_H

#include <cstdint>

namespace neverd::m68k {

enum class Core : uint8_t { M68000, M68010, M68020 };

} // namespace neverd::m68k

#endif // NEVERD_DECODE_M68K_CORE_H
