//===- X86CetEncoding.h - Canonical shadow-stack encodings ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_LIFT_X86_X86CETENCODING_H
#define NEVERD_LIB_LIFT_X86_X86CETENCODING_H

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>

namespace neverd::x86cet {
enum class Operation { Read, Increment };

struct RegisterOperand {
  unsigned Number;
  uint16_t Size;
};

/// The bounded canonical encoding domain shared by execution profiles and
/// recovery proofs. Matching bytes do not establish whether CET is enabled.
/// Callers must already establish 64-bit instruction mode; REX bytes do not
/// have the same instruction-prefix meaning in 32-bit mode.
/// With shadow stacks disabled, Intel SDM defines Read as preserving all
/// destination bits (also for r32); Increment instead raises #UD.
inline std::optional<RegisterOperand>
decodeCanonicalOperand(llvm::ArrayRef<uint8_t> Bytes, Operation Op) {
  if ((Bytes.size() != 4 && Bytes.size() != 5) || Bytes[0] != 0xf3)
    return std::nullopt;
  unsigned I = 1;
  uint8_t Rex = 0;
  if (Bytes.size() == 5) {
    // REX.W/B select width/bank. Other and repeated prefixes are outside
    // this domain, even when a decoder normalizes them to the same mnemonic.
    Rex = Bytes[I++];
    if (Rex != 0x40 && Rex != 0x41 && Rex != 0x48 && Rex != 0x49)
      return std::nullopt;
  }
  const bool Read = Op == Operation::Read;
  const uint8_t ModRM = Bytes[I + 2];
  if (Bytes[I] != 0x0f || Bytes[I + 1] != (Read ? 0x1e : 0xae) ||
      (ModRM & 0xf8) != (Read ? 0xc8 : 0xe8))
    return std::nullopt;
  return RegisterOperand{(ModRM & 7U) | ((Rex & 1U) << 3),
                         static_cast<uint16_t>((Rex & 8) ? 8 : 4)};
}
} // namespace neverd::x86cet
#endif
