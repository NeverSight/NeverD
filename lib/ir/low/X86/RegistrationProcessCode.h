//===- RegistrationProcessCode.h - Immutable PE32 instructions -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode a process instruction together with its checked physical fixups.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONPROCESSCODE_H
#define NEVERD_IR_LOW_X86_REGISTRATIONPROCESSCODE_H

#include "neverd/decode/InstructionRelocations.h"
#include "neverd/loader/ReadOnlyBytesScope.h"

#include <cstddef>
#include <optional>

namespace neverd::registration_state {
class RegistrationProcessCode {
public:
  RegistrationProcessCode(const BinaryImage &Image, size_t &Work);
  bool init();
  /// The raw detail has the lifetime of one decode on this decoder.
  std::optional<InstructionRelocations> read(va_t PC, DecodedInsn &Insn);
  Decoder &decoder() { return Dec; }

private:
  const BinaryImage &Image;
  size_t &Work;
  IndexedPE32CodeBytes Bytes;
  Decoder Dec;
  const Segment *LastSegment = nullptr;
};
} // namespace neverd::registration_state
#endif
