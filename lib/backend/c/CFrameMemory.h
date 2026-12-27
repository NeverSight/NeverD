//===- CFrameMemory.h - Bounded frame address uses -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Storage bounds for one shared frame, or for a borrow whose entire span
/// stays live, including initializers only partly overwritten by a call.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CFRAMEMEMORY_H
#define NEVERD_LIB_BACKEND_C_CFRAMEMEMORY_H

#include "neverd/ArchSupport.h"
#include "neverd/ir/SourceFrameStorage.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

namespace neverd {

/// Half-open interval in the original synthetic allocation. Slot names and
/// analysis keys stay in their original coordinates until emission.
struct CFrameBounds {
  uint64_t Begin;
  uint64_t End;

  bool contains(uint64_t Offset, uint64_t Bytes) const {
    return Offset >= Begin && Offset <= End && Bytes <= End - Offset;
  }
};

/// The two C routes have the same entry residue, but LLVM may ask for more
/// alignment. Leave enough padding for every address to keep its low bits.
inline std::optional<CFrameBounds>
frameStorageBounds(SourceFrameStorage Storage, uint64_t Base, uint64_t Size,
                   uint64_t Alignment = kSyntheticStackAlignment) {
  if (Storage.Saved >= Storage.Depth || Storage.Depth > Base || Base > Size)
    return std::nullopt;
  Alignment = std::max(Alignment, kSyntheticStackAlignment);
  const uint64_t Begin = (Base - Storage.Depth) & ~(Alignment - 1);
  const uint64_t End = Storage.Saved ? Base - Storage.Saved : Size;
  if (!Begin && End == Size)
    return std::nullopt;
  return CFrameBounds{Begin, End};
}

/// A byte count never establishes the object's size. Require a complete,
/// independently observed scalar contained below the entry SP.
inline bool frameScalarHoldsBytes(int64_t Offset, uint64_t Size,
                                  uint64_t Bytes) {
  return Offset < 0 && (Size == 1 || Size == 2 || Size == 4 || Size == 8) &&
         Offset <= -static_cast<int64_t>(Size) && Bytes && Bytes <= Size;
}

/// A wider transfer cannot be split across C locals. When the only
/// address uses are bounded transfers and the independent observations
/// account for every byte, keep the fields in one record but omit the
/// synthetic frame margins. Add the observed scalars in address order;
/// neither a length argument nor a hole supplies missing fields.
class BorrowedFrameSpan {
  int64_t First = 0;
  int64_t End = 0;
  int64_t RequiredEnd = 0;
  bool SpansFields = false;

public:
  bool add(int64_t Offset, uint64_t Size, uint64_t Borrowed) {
    if (!frameScalarHoldsBytes(Offset, Size, Size) ||
        Offset == std::numeric_limits<int64_t>::min() ||
        Borrowed > static_cast<uint64_t>(-Offset))
      return false;
    if (!First) {
      First = Offset;
      RequiredEnd = Offset;
    } else if (Offset < End || (Offset != End && RequiredEnd > End) ||
               static_cast<uint64_t>(Offset - First) % Size) {
      return false;
    }
    End = Offset + static_cast<int64_t>(Size);
    SpansFields |= Borrowed > Size;
    RequiredEnd =
        std::max(RequiredEnd, Offset + static_cast<int64_t>(Borrowed));
    return true;
  }

  bool complete() const { return SpansFields && RequiredEnd <= End; }
  int64_t first() const { return First; }
  int64_t end() const { return End; }
};

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_CFRAMEMEMORY_H
