//===- FastImageBytes.cpp - Bytes an image never changes ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads the bytes of an image that no relocation touches and no code can
/// write, and lists where the loader relocates.
///
//===----------------------------------------------------------------------===//

#include "FastImageBytes.h"

#include "neverd/loader/BinaryImage.h"

#include <algorithm>

using namespace neverd;

std::vector<va_t> neverd::fast::relocatedAddresses(const BinaryImage &Image) {
  std::vector<va_t> At;
  At.reserve(Image.Relocations.size() + Image.BaseRelocations.size());
  for (const RelocationEntry &Entry : Image.Relocations)
    At.push_back(Entry.Address);
  for (const BaseRelocation &Entry : Image.BaseRelocations)
    At.push_back(Entry.Address);
  std::sort(At.begin(), At.end());
  return At;
}

std::optional<uint64_t>
neverd::fast::unrelocatedBytes(const BinaryImage &Image,
                               llvm::ArrayRef<va_t> RelocatedAt, va_t At,
                               unsigned Bytes, bool AmongCode, bool Writable) {
  if (Bytes == 0 || Bytes > sizeof(uint64_t))
    return std::nullopt;
  const Segment *Seg = Image.getSegmentFor(At);
  if (!Seg || (Seg->isWritable() && !Writable) ||
      (AmongCode && !Seg->isExecutable()) || At - Seg->VA > Seg->Data.size() ||
      Bytes > Seg->Data.size() - (At - Seg->VA))
    return std::nullopt;
  // A relocation writes no more than a register holds.
  constexpr va_t Widest = sizeof(uint64_t);
  const auto *Near = std::lower_bound(RelocatedAt.begin(), RelocatedAt.end(),
                                      At >= Widest - 1 ? At - (Widest - 1) : 0);
  if (Near != RelocatedAt.end() && *Near < At + Bytes)
    return std::nullopt;
  const uint8_t *First = Seg->Data.data() + (At - Seg->VA);
  uint64_t Value = 0;
  for (unsigned I = 0; I < Bytes; ++I)
    Value |= uint64_t(First[I])
             << (8 * (archLittleEndian(Image.Arch) ? I : Bytes - 1 - I));
  return Value;
}
