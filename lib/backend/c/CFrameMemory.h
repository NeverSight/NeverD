//===- CFrameMemory.h - Bounded frame address uses -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A byte routine can borrow one scalar's address without observing the
/// surrounding stack layout. Preserve the entire borrowed span as live,
/// including initializers only partly overwritten by a destination call.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CFRAMEMEMORY_H
#define NEVERD_LIB_BACKEND_C_CFRAMEMEMORY_H

#include <algorithm>
#include <cstdint>
#include <limits>

namespace neverd {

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
