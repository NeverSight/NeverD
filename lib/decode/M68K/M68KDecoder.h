//===- M68KDecoder.h - 68000 instruction decoder --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode physical M68000-family instruction records for an explicit core.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DECODE_M68K_M68KDECODER_H
#define NEVERD_LIB_DECODE_M68K_M68KDECODER_H

#include "neverd/decode/M68K/InstructionIDs.h"

#include "capstone/capstone.h"
#include "llvm/ADT/ArrayRef.h"

#include <cstdint>

namespace neverd::m68k {

enum class Core : uint8_t { M68000, M68010, M68020 };

/// The caller owns the instruction and its detail buffer. A failed decode
/// publishes no size and must not be used for control flow or lifting.
bool decode(llvm::ArrayRef<uint8_t> Code, uint32_t Address, cs_insn &Insn,
            bool Text, Core CPU = Core::M68000);

} // namespace neverd::m68k

#endif // NEVERD_LIB_DECODE_M68K_M68KDECODER_H
