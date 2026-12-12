//===- AArch64SMETransfer.h - Physical SME storage ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64SMETRANSFER_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64SMETRANSFER_H

#include <cstdint>

namespace neverd {

/// ZA loads/stores select (Wv + imm4) modulo SVL in bytes and use the
/// same imm4 as a multiple of SVL at the base. ZT0 instead transfers a
/// single 64-byte table with no selector or displacement. Neither writes
/// the base. Other tile and predicated forms are different operations.
struct AArch64SMETransfer {
  uint32_t Word;

  constexpr bool array() const { return (Word & 0xffdf9c10u) == 0xe1000000u; }
  constexpr bool table() const { return (Word & 0xffdffc1fu) == 0xe11f8000u; }
  constexpr bool store() const { return Word & (1u << 21); }
  constexpr unsigned base() const { return (Word >> 5) & 31u; }
  constexpr unsigned selector() const { return 12 + ((Word >> 13) & 3u); }
  constexpr unsigned offset() const { return Word & 15u; }
};

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64SMETRANSFER_H
