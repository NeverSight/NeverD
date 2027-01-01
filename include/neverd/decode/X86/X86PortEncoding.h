//===- X86PortEncoding.h - Port I/O opcode fields -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_X86_X86PORTENCODING_H
#define NEVERD_DECODE_X86_X86PORTENCODING_H

#include <cstdint>
#include <optional>

namespace neverd {

/// IN, OUT, INS and OUTS have the same direction and width bits in all
/// execution modes. Callers own prefix validation and the effective operand
/// size. An immediate port number is always an unsigned byte.
struct X86PortOpcode {
  bool Input, String, Immediate;
  unsigned Bytes;
};

constexpr std::optional<X86PortOpcode> x86PortOpcode(uint8_t Opcode,
                                                     bool Operand16) {
  const bool String = (Opcode & 0xfc) == 0x6c;
  const bool Immediate = (Opcode & 0xfc) == 0xe4;
  if (!String && !Immediate && (Opcode & 0xfc) != 0xec)
    return std::nullopt;
  return X86PortOpcode{!(Opcode & 2), String, Immediate,
                       !(Opcode & 1) ? 1u
                       : Operand16   ? 2u
                                     : 4u};
}

} // namespace neverd

#endif // NEVERD_DECODE_X86_X86PORTENCODING_H
