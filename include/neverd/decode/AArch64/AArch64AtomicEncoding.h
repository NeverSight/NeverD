//===- AArch64AtomicEncoding.h - LSE instruction identity -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Shared instruction identity for AArch64 scalar LSE and compare pairs.

#ifndef NEVERD_DECODE_AARCH64_AARCH64ATOMICENCODING_H
#define NEVERD_DECODE_AARCH64_AARCH64ATOMICENCODING_H

#include "neverd/ir/intrinsics/AArch64/AArch64LSUI.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <cstdint>

namespace neverd::a64atomic {
#define NEVERD_AARCH64_ATOMIC_FIELD(Name, Value)                               \
  inline constexpr unsigned Name = Value;
#include "neverd/decode/AArch64/AArch64AtomicInstructions.def"
#undef NEVERD_AARCH64_ATOMIC_FIELD

enum class Operation {
#define NEVERD_AARCH64_ATOMIC_RMW(Name, Kind, Mask, Value) Kind,
#define NEVERD_AARCH64_ATOMIC_COMPARE NEVERD_AARCH64_ATOMIC_RMW
#define NEVERD_AARCH64_ATOMIC_PAIR NEVERD_AARCH64_ATOMIC_RMW
#include "neverd/decode/AArch64/AArch64AtomicInstructions.def"
#undef NEVERD_AARCH64_ATOMIC_RMW
#undef NEVERD_AARCH64_ATOMIC_COMPARE
#undef NEVERD_AARCH64_ATOMIC_PAIR
};

/// The lift path reads ordering and narrow width from the suffix. Generate
/// that spelling from the same token as the emulator's instruction id.
struct Opcode {
  unsigned Id = 0;
  char Name[sizeof("ldsmaxalh")]{};

  constexpr Opcode() = default;
  template <unsigned N>
  consteval Opcode(unsigned Id, const char (&Token)[N]) : Id(Id) {
    static_assert(N <= sizeof(Name));
    for (unsigned I = 0; I + 1 < N; ++I)
      Name[I] = Token[I] - 'A' + 'a';
  }
};

struct Encoding {
  uint32_t Mask, Value;
  Operation Kind;
  Opcode IDs[4][3];
  bool pair() const { return Kind == Operation::ComparePair; }
  unsigned sizeIndex(uint32_t Word) const { return Word >> 30; }
  const Opcode &opcode(uint32_t Word) const {
    const bool Compare = Kind == Operation::Compare || pair();
    const unsigned Acquire =
        (Word >> (Compare ? CompareAcquireShift : RMWAcquireShift)) & 1;
    const unsigned Release =
        (Word >> (Compare ? CompareReleaseShift : RMWReleaseShift)) & 1;
    const unsigned Width = pair() ? 0 : std::min(sizeIndex(Word), 2u);
    return IDs[Acquire + 2 * Release][Width];
  }
};
#define NEVERD_A64_OPCODE(Name)                                                \
  Opcode { AARCH64_INS_##Name, #Name }
#define ATOMIC_IDS(Name)                                                       \
  {NEVERD_A64_OPCODE(Name##B), NEVERD_A64_OPCODE(Name##H),                     \
   NEVERD_A64_OPCODE(Name)}
inline constexpr Encoding Encodings[] = {
#define NEVERD_AARCH64_ATOMIC_RMW(Name, Kind, Mask, Value)                     \
  {Mask,                                                                       \
   Value,                                                                      \
   Operation::Kind,                                                            \
   {ATOMIC_IDS(Name), ATOMIC_IDS(Name##A), ATOMIC_IDS(Name##L),                \
    ATOMIC_IDS(Name##AL)}},
#define NEVERD_AARCH64_ATOMIC_COMPARE NEVERD_AARCH64_ATOMIC_RMW
#define NEVERD_AARCH64_ATOMIC_PAIR(Name, Kind, Mask, Value)                    \
  {Mask,                                                                       \
   Value,                                                                      \
   Operation::Kind,                                                            \
   {{NEVERD_A64_OPCODE(Name)},                                                 \
    {NEVERD_A64_OPCODE(Name##A)},                                              \
    {NEVERD_A64_OPCODE(Name##L)},                                              \
    {NEVERD_A64_OPCODE(Name##AL)}}},
#include "neverd/decode/AArch64/AArch64AtomicInstructions.def"
#undef NEVERD_AARCH64_ATOMIC_RMW
#undef NEVERD_AARCH64_ATOMIC_COMPARE
#undef NEVERD_AARCH64_ATOMIC_PAIR
};
#undef ATOMIC_IDS
#undef NEVERD_A64_OPCODE

// The pinned Capstone predates FEAT_LSUI. Keep the extension outside
// its instruction and alias ranges. W and X forms share an ID as in LSE.
inline constexpr unsigned kLSUIFirst = AARCH64_INS_ALIAS_END + 1;
inline constexpr unsigned kLSUICompare = 9; // after SWPT (op 8)
inline constexpr unsigned lsuiId(AArch64LSUI Form) {
  return kLSUIFirst + 4 * (Form.compare() ? kLSUICompare : Form.operation()) +
         2 * Form.acquireBit() + Form.release();
}

} // namespace neverd::a64atomic

#endif // NEVERD_DECODE_AARCH64_AARCH64ATOMICENCODING_H
