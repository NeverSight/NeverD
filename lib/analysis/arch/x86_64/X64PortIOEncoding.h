//===- X64PortIOEncoding.h - Authenticated port operands -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share exact long-mode port decoding between source admission and execution.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PORTIOENCODING_H
#define NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PORTIOENCODING_H

#include "X64SegmentEncoding.h"

#include "neverd/decode/X86/X86PortEncoding.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace neverd::analysis::detail {

struct X64PortIOEncoding {
  bool Input = false, String = false, Repeat = false;
  unsigned Bytes = 1, AddressBytes = 8, Segment = 0;
  std::optional<uint8_t> ImmediatePort;
};

inline std::optional<X64PortIOEncoding>
x64PortIOEncoding(llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.empty() || Bytes.size() > 15)
    return std::nullopt;
  std::vector<uint8_t> Element;
  bool Repeat = false;
  size_t P = 0;
  for (; P != Bytes.size(); ++P) {
    const auto B = Bytes[P];
    if (B == 0xf3) {
      if (Repeat)
        return std::nullopt;
      Repeat = true;
    } else if (B == 0x66 || B == 0x67 || B == 0x26 || B == 0x2e || B == 0x36 ||
               B == 0x3e || B == 0x64 || B == 0x65) {
      Element.push_back(B);
    } else {
      break;
    }
  }
  Element.insert(Element.end(), Bytes.begin() + P, Bytes.end());
  P = 0;
  X64SegmentPrefixes Prefix;
  if (!x64SegmentPrefixes(Element, P, Prefix))
    return std::nullopt;
  // REX.W overrides 66, but port transfers remain capped at a dword.
  auto Op = x86PortOpcode(Element[P++], Prefix.Operand16 && !(Prefix.Rex & 8));
  if (!Op || (!Op->String && Repeat) ||
      P + unsigned(Op->Immediate) != Element.size())
    return std::nullopt;
  X64PortIOEncoding F;
  F.Input = Op->Input;
  F.String = Op->String;
  F.Repeat = Repeat;
  F.Bytes = Op->Bytes;
  F.AddressBytes = Prefix.AddressBytes;
  F.Segment = Prefix.Segment;
  if (Op->Immediate)
    F.ImmediatePort = Element[P];
  return F;
}

} // namespace neverd::analysis::detail

#endif // NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PORTIOENCODING_H
