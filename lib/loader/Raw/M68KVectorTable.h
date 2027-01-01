//===- M68KVectorTable.h - M68K system exception vectors -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the initial stack pointer, reset PC and assigned handler slots of
/// an explicitly mapped M68K vector table or a linear cartridge.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_RAW_M68KVECTORTABLE_H
#define NEVERD_LIB_LOADER_RAW_M68KVECTORTABLE_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <map>
#include <optional>

namespace neverd::m68k::vectors {

#define NEVERD_M68K_VECTOR_FIELD(Id, Value)                                    \
  inline constexpr uint32_t k##Id = Value;
#include "neverd/loader/Raw/RawFingerprints.def"

/// An entry needs an aligned, complete instruction word in the code region.
bool namesInstruction(uint64_t Size, va_t Base, uint64_t CodeOffset,
                      va_t Address);

/// The reset PC is a guest address, not an offset from Base.
std::optional<va_t> readReset(llvm::ArrayRef<uint8_t> Bytes, va_t Base,
                              uint64_t CodeOffset);

/// Keep the first assigned slot for each unique aligned instruction address.
std::map<va_t, unsigned> readHandlers(llvm::ArrayRef<uint8_t> Bytes, va_t Base,
                                      uint64_t CodeOffset,
                                      InstructionMode Mode);

} // namespace neverd::m68k::vectors

#endif // NEVERD_LIB_LOADER_RAW_M68KVECTORTABLE_H
