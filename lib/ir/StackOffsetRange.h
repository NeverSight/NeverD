//===- StackOffsetRange.h - Stack displacement bounds ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Arithmetic shared by LowIR's return-slot proof and the frame footprint.
/// Each analysis decides which paths and which definitions supply a bound.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_STACKOFFSETRANGE_H
#define NEVERD_LIB_IR_STACKOFFSETRANGE_H

#include <cstdint>
#include <limits>

namespace neverd {

constexpr int64_t kNoLowerBound = std::numeric_limits<int64_t>::min();
constexpr int64_t kNoUpperBound = std::numeric_limits<int64_t>::max();

struct StackOffsetRange {
  uint64_t Base = 0;
  int64_t Lo = 0;
  int64_t Hi = 0;

  /// Include another range relative to the same base. A bound still moving
  /// around a loop widens independently of the other bound.
  void include(const StackOffsetRange &Other, bool Widen) {
    if (Other.Lo < Lo)
      Lo = Widen ? kNoLowerBound : Other.Lo;
    if (Other.Hi > Hi)
      Hi = Widen ? kNoUpperBound : Other.Hi;
  }

  /// The caller bounds finite offsets and the adjustment before adding.
  StackOffsetRange shifted(int64_t Delta) const {
    const auto Shift = [Delta](int64_t Bound) {
      return Bound == kNoLowerBound || Bound == kNoUpperBound ? Bound
                                                              : Bound + Delta;
    };
    return {Base, Shift(Lo), Shift(Hi)};
  }

  bool operator==(const StackOffsetRange &O) const {
    return Base == O.Base && Lo == O.Lo && Hi == O.Hi;
  }
  bool operator!=(const StackOffsetRange &O) const { return !(*this == O); }
};

} // namespace neverd

#endif // NEVERD_LIB_IR_STACKOFFSETRANGE_H
