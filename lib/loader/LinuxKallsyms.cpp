//===- LinuxKallsyms.cpp - Compressed names, tokens and markers -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxKallsyms.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::linux_kallsyms {
llvm::ArrayRef<uint8_t> nextEncodedName(llvm::ArrayRef<uint8_t> Bytes,
                                        size_t &Position, bool Extended) {
  if (Position >= Bytes.size())
    return {};
  unsigned Length = Bytes[Position++];
  if (Extended && (Length & 0x80)) {
    if (Position == Bytes.size() || !Bytes[Position] || Bytes[Position] & 0x80)
      return {};
    Length = (Length & 0x7f) | (unsigned(Bytes[Position++]) << 7);
  }
  if (!Length || Length > Bytes.size() - Position)
    return {};
  const auto Encoded = Bytes.slice(Position, Length);
  Position += Length;
  return Encoded;
}

// scripts/kallsyms.c emits 256 NUL-terminated tokens followed by an aligned
// array of u16 offsets. Check every string boundary.
std::optional<size_t> readTokens(llvm::StringRef File, size_t Index,
                                 Tokens &Dictionary) {
  const auto *Offsets = reinterpret_cast<const uint8_t *>(File.data() + Index);
  const uint16_t Last = readLE<uint16_t>(Offsets + 510);
  if (Last < 255 || Last >= Index || readLE<uint16_t>(Offsets) != 0)
    return std::nullopt;
  uint16_t Prev = 0;
  for (unsigned I = 1; I < 256; ++I) {
    const uint16_t Next = readLE<uint16_t>(Offsets + 2 * I);
    if (Next <= Prev)
      return std::nullopt;
    Prev = Next;
  }
  const size_t Alignment =
      Index % Wide.Alignment ? Standard.Alignment : Wide.Alignment;
  for (size_t End = Index; End > Index - Alignment && File[End - 1] == 0;
       --End) {
    const size_t Separator = File.rfind('\0', End - 1);
    if (Separator == llvm::StringRef::npos || Separator + 1 < Last)
      continue;
    const size_t Start = Separator + 1 - Last;
    if (Start % Compact.Alignment)
      continue;
    size_t Offset = 0;
    bool Matches = true;
    for (unsigned I = 0; I < 256; ++I) {
      if (Offset != readLE<uint16_t>(Offsets + 2 * I)) {
        Matches = false;
        break;
      }
      const size_t Zero = File.find('\0', Start + Offset);
      if (Zero >= End) {
        Matches = false;
        break;
      }
      Dictionary[I] = File.slice(Start + Offset, Zero);
      Offset = Zero + 1 - Start;
    }
    // Android x86 kernels also contain unrelated u16 identity maps
    // preceded by zeroes. An all-empty dictionary cannot encode even a
    // symbol type and must not consume the name table search budget.
    if (Matches && Start + Offset == End && Offset > Dictionary.size())
      return Start;
  }
  return std::nullopt;
}

// kallsyms_seqs_of_names is a permutation of 24-bit big-endian indices.
bool validNameIndex(llvm::ArrayRef<uint8_t> Bytes, size_t Count) {
  if (Count > (1U << 24) || Count > Bytes.size() / 3)
    return false;
  llvm::BitVector Seen(Count);
  for (size_t At = 0; At < 3 * Count; At += 3) {
    const unsigned Index = (unsigned(Bytes[At]) << 16) |
                           (unsigned(Bytes[At + 1]) << 8) | Bytes[At + 2];
    if (Index >= Count || Seen.test(Index))
      return false;
    Seen.set(Index);
  }
  return true;
}

NameTables nameTables(llvm::ArrayRef<uint8_t> Bytes, size_t Limit,
                      Layout Format, size_t SequenceBytes) {
  const size_t Alignment = Format.Alignment, Width = Format.MarkerWidth;
  if (Limit < Alignment || Limit % Alignment)
    return {};
  const auto marker = [&](size_t At) -> uint64_t {
    return Width == 8 ? readLE<uint64_t>(&Bytes[At])
                      : readLE<uint32_t>(&Bytes[At]);
  };
  // Skip at most one alignment gap. The first marker itself is zero.
  size_t End = Limit;
  while (End > Limit - Alignment + Width && !marker(End - Width))
    End -= Width;
  size_t Start = End - Width;
  uint64_t Value = marker(Start);
  const uint64_t Last = Value;
  while (Value && Start >= Width) {
    Start -= Width;
    const auto Previous = marker(Start);
    if (Previous >= Value)
      return {};
    Value = Previous;
  }
  if (Value || Start % Alignment || Last > Start ||
      Start - Last < 2 * Alignment)
    return {};
  const size_t NumMarkers = (End - Start) / Width;
  // A full group of three-byte sequence indices is already aligned.
  // A shorter run of increasing words cannot describe this permutation.
  // Reject it before searching the entire possible name-length window.
  if (SequenceBytes &&
      llvm::divideCeil(SequenceBytes, 3 * MarkerStride) != NumMarkers)
    return {};
  const size_t MinCount = (NumMarkers - 1) * MarkerStride + 1;
  // The last marker points at the final group of at most 256 names, each
  // with a one- or two-byte length. Only this interval can contain the count.
  const size_t BeforeGroup = Start - Last;
  const size_t Padding = 2 * Alignment - 1;
  const size_t Min =
      BeforeGroup -
      std::min(BeforeGroup, MarkerStride * (KernelNameLength + 2) + Padding);
  NameTables Tables;
  for (size_t At = llvm::alignDown(BeforeGroup - Alignment, Alignment);
       At >= Alignment && At >= Min; At -= Alignment) {
    const size_t Count = readLE<uint32_t>(&Bytes[At]);
    if (Count < MinCount || Count - MinCount >= MarkerStride ||
        !llvm::all_of(
            Bytes.slice(At + 4, Alignment - 4), [](uint8_t B) { return !B; }))
      continue;
    Tables.push_back({At, Start, BeforeGroup});
  }
  return Tables;
}

bool validPaddedIndex(llvm::ArrayRef<uint8_t> Bytes, size_t Count) {
  return validNameIndex(Bytes, Count) &&
         llvm::all_of(Bytes.drop_front(3 * Count),
                      [](uint8_t B) { return !B; });
}

void visitNameIndices(
    llvm::ArrayRef<uint8_t> Bytes, size_t TokenTable, unsigned Alignment,
    llvm::function_ref<bool(size_t Start, size_t Size)> Visit) {
  // Each symbol also needs a u32 offset and at least two encoded name bytes.
  const size_t MaxCount = std::min<size_t>(TokenTable / 9, 1U << 24);
  const size_t MaxBytes = llvm::alignTo(MaxCount * 3, Alignment);
  for (size_t Size = Alignment; Size <= MaxBytes; Size += Alignment) {
    const size_t Sequence = TokenTable - Size;
    const size_t NumMarkers = llvm::divideCeil(Size, 3 * MarkerStride);
    const size_t MarkerBytes = llvm::alignTo(NumMarkers * 4, Alignment);
    if (Sequence < MarkerBytes)
      break;
    const size_t Markers = Sequence - MarkerBytes;
    const size_t End = Markers + NumMarkers * 4;
    if (readLE<uint32_t>(&Bytes[Markers]) ||
        (NumMarkers > 1 && !readLE<uint32_t>(&Bytes[Markers + 4])) ||
        (End != Sequence && readLE<uint32_t>(&Bytes[End])))
      continue;
    if (Visit(Sequence, Size))
      return;
  }
}

} // namespace neverd::linux_kallsyms
