//===- FrameRegion.cpp - Storage for a frame's objects --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/FrameRegion.h"

#include "neverd/ArchSupport.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/bit.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace neverd {

std::optional<uint64_t> FrameStorage::offsetOf(int64_t Displacement) const {
  std::optional<uint64_t> Past;
  for (const FramePiece &Piece : Pieces) {
    if (Displacement >= Piece.Region.Begin && Displacement < Piece.Region.End)
      return Piece.Offset +
             static_cast<uint64_t>(Displacement - Piece.Region.Begin);
    if (Displacement == Piece.Region.End)
      Past = Piece.Offset + Piece.size();
  }
  return Past;
}

std::string frameSlotName(int64_t Displacement) {
  const uint64_t Magnitude =
      Displacement < 0 ? uint64_t{0} - static_cast<uint64_t>(Displacement)
                       : static_cast<uint64_t>(Displacement);
  return (Displacement < 0 ? "var_m" : "var_") + llvm::utohexstr(Magnitude);
}

bool isFrameSlotName(llvm::StringRef Name) {
  if (!Name.consume_front("var_"))
    return false;
  Name.consume_front("m");
  return !Name.empty() && llvm::all_of(Name, [](char C) {
    return llvm::isDigit(C) || (C >= 'A' && C <= 'F');
  });
}

uint64_t frameRegionAlignment(const FrameRegion &Region, uint64_t EntryOffset,
                              bool AsStack) {
  const auto Size = static_cast<uint64_t>(Region.End - Region.Begin);
  const uint64_t Begin = EntryOffset + static_cast<uint64_t>(Region.Begin);
  uint64_t Alignment = AsStack ? kSyntheticStackAlignment : sizeof(uint64_t);
  while (Alignment > 1 && (0 - Begin) % Alignment + Alignment > Size)
    Alignment /= 2;
  // An observed address may need more low bits than the object itself.
  // Conversely a known aligned access can require more than the entry ABI.
  return std::max(Alignment, Region.BorrowAlignment);
}

uint64_t frameBitsAlignment(uint64_t Bits) {
  return llvm::bit_ceil(std::min(Bits, kSyntheticStackAlignment - 1) + 1);
}

namespace {

/// Puts the pieces one behind the other, each time the one that needs the
/// fewest bytes before it, and of those the first.
FrameStorage pack(std::vector<FramePiece> Pieces, uint64_t EntryOffset) {
  FrameStorage Storage;
  for (auto Free = Pieces.begin(); Free != Pieces.end(); ++Free) {
    const auto Padding = [&](const FramePiece &Piece) {
      return (EntryOffset + static_cast<uint64_t>(Piece.Region.Begin) -
              Storage.Size) %
             Piece.Alignment;
    };
    const auto Next = std::min_element(
        Free, Pieces.end(), [&](const FramePiece &A, const FramePiece &B) {
          return Padding(A) < Padding(B);
        });
    // The others keep their order.
    std::rotate(Free, Next, std::next(Next));
    Free->Offset = Storage.Size + Padding(*Free);
    Storage.Alignment = std::max(Storage.Alignment, Free->Alignment);
    Storage.Size = Free->Offset + Free->size();
  }
  Storage.Pieces = std::move(Pieces);
  return Storage;
}

} // namespace

FrameStorage layOutFrameStorage(std::vector<FramePiece> Pieces,
                                uint64_t EntryOffset, bool NamesEntry) {
  if (Pieces.empty()) {
    FrameStorage Storage;
    if (NamesEntry) {
      Storage.Size = Storage.Alignment = kSyntheticStackAlignment;
      Storage.EntryPlace =
          static_cast<int64_t>(EntryOffset % kSyntheticStackAlignment);
    }
    return Storage;
  }
  // The region that holds the entry stack pointer or ends there tells its
  // place, else the largest does.
  const auto Holds = [](const FramePiece &Piece) {
    return Piece.Region.Begin <= 0 && Piece.Region.End >= 0;
  };
  auto Told = std::find_if(Pieces.begin(), Pieces.end(), Holds);
  if (Told == Pieces.end())
    Told = std::max_element(Pieces.begin(), Pieces.end(),
                            [](const FramePiece &A, const FramePiece &B) {
                              return A.size() < B.size();
                            });
  if (NamesEntry)
    Told->Alignment = kSyntheticStackAlignment;
  const FrameRegion Teller = Told->Region;

  FrameStorage Storage = pack(Pieces, EntryOffset);
  // Small pieces that come first may leave a larger one no place it fits, and
  // one with an odd end leaves none behind it.
  const auto Fits = [](const FramePiece &Piece) {
    return std::pair(Piece.Alignment, Piece.size() % Piece.Alignment == 0);
  };
  std::stable_sort(Pieces.begin(), Pieces.end(),
                   [&](const FramePiece &A, const FramePiece &B) {
                     return Fits(A) > Fits(B);
                   });
  if (FrameStorage Other = pack(std::move(Pieces), EntryOffset);
      Other.Size < Storage.Size)
    Storage = std::move(Other);
  for (const FramePiece &Piece : Storage.Pieces)
    if (Piece.Region == Teller)
      Storage.EntryPlace =
          static_cast<int64_t>(Piece.Offset) - Piece.Region.Begin;
  return Storage;
}

} // namespace neverd
