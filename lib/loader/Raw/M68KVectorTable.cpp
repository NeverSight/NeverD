//===- M68KVectorTable.cpp - M68K system exception vectors ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "M68KVectorTable.h"

#include "llvm/Support/Endian.h"

namespace neverd::m68k::vectors {

bool namesInstruction(uint64_t Size, va_t Base, uint64_t CodeOffset,
                      va_t Address) {
  if (Address < Base || (Address & 1))
    return false;
  const auto At = Address - Base;
  return At >= CodeOffset && At < Size && Size - At >= sizeof(uint16_t);
}

std::optional<va_t> readReset(llvm::ArrayRef<uint8_t> Bytes, va_t Base,
                              uint64_t CodeOffset) {
  if ((Base & 1) || CodeOffset < kTableSize || Bytes.size() < CodeOffset ||
      (llvm::support::endian::read32be(Bytes.data()) & 1))
    return std::nullopt;
  const auto Entry =
      llvm::support::endian::read32be(Bytes.data() + kResetVector);
  if (!namesInstruction(Bytes.size(), Base, CodeOffset, Entry))
    return std::nullopt;
  return Entry;
}

std::map<va_t, unsigned> readHandlers(llvm::ArrayRef<uint8_t> Bytes, va_t Base,
                                      uint64_t CodeOffset,
                                      InstructionMode Mode) {
  std::map<va_t, unsigned> Handlers;
  if (CodeOffset < kTableSize || Bytes.size() < CodeOffset)
    return Handlers;
  const auto Collect = [&](unsigned First, unsigned Last,
                           InstructionMode Minimum) {
    if (Minimum != InstructionMode::Default && Mode != Minimum &&
        !(Minimum == InstructionMode::M68010 &&
          Mode == InstructionMode::M68020))
      return;
    for (unsigned V = First; V <= Last; ++V) {
      const auto Address =
          llvm::support::endian::read32be(Bytes.data() + V * sizeof(uint32_t));
      if (namesInstruction(Bytes.size(), Base, CodeOffset, Address))
        Handlers.try_emplace(Address, V);
    }
  };
#define NEVERD_M68K_VECTOR_RANGE(First, Last, Minimum)                         \
  static_assert(((Last) + 1) * sizeof(uint32_t) <= kTableSize);                \
  Collect(First, Last, InstructionMode::Minimum);
#include "neverd/loader/Raw/RawFingerprints.def"
  return Handlers;
}

} // namespace neverd::m68k::vectors
