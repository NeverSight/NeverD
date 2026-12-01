//===- X86UD0Entry.h - x64 length-sensitive UD0 entry ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate the original fallthrough from a leaf's entry to its terminal UD0.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_X86_X86UD0ENTRY_H
#define NEVERD_LOADER_X86_X86UD0ENTRY_H

#include "neverd/ir/X86/X86UndefinedOpcodeRules.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <optional>

namespace neverd {

inline std::optional<uint64_t> x86UD0EntryPadding(const BinaryImage *Image,
                                                  va_t Entry, va_t Fault,
                                                  const X86UD0Encoding &E) {
  if (!Image || E.Size != x86::kMaxInstructionLen || Fault < Entry)
    return std::nullopt;
  const auto *Segment = Image->getSegmentFor(Entry);
  if (!Segment || !Segment->isExecutable())
    return std::nullopt;
  const uint64_t Offset = Fault - Segment->VA;
  if (Offset > Segment->Data.size() || E.Size > Segment->Data.size() - Offset)
    return std::nullopt;
  const auto *Bytes = Segment->Data.data();
  if (!std::all_of(Bytes + (Entry - Segment->VA), Bytes + Offset,
                   [](uint8_t B) { return B == 0x90; }))
    return std::nullopt;
  for (unsigned I = 0; I < E.Size; ++I)
    if (Bytes[Offset + I] != E.byte(I))
      return std::nullopt;
  return Fault - Entry;
}

} // namespace neverd

#endif // NEVERD_LOADER_X86_X86UD0ENTRY_H
