//===- SPUDecoder.h - Cell SPU decoder ------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Publish one checked local-store word to the native decoder.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DECODE_SPU_SPUDECODER_H
#define NEVERD_LIB_DECODE_SPU_SPUDECODER_H

#include "capstone/capstone.h"
#include "llvm/ADT/ArrayRef.h"

#include <cstdint>

namespace neverd::spu {

bool decode(llvm::ArrayRef<uint8_t> Code, uint64_t PC, cs_insn &I, bool Text);

} // namespace neverd::spu

#endif // NEVERD_LIB_DECODE_SPU_SPUDECODER_H
