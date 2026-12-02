//===- WideInteger.h - Signed and unsigned 128-bit integers ------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// 128-bit integers for exact bound arithmetic on 64-bit values: the
/// compiler's own where it has one (GCC and Clang), else a portable pair of
/// words with the operations those bounds use (MSVC has no 128-bit type).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_WIDEINTEGER_H
#define NEVERD_SUPPORT_WIDEINTEGER_H

#include <cstdint>
#include <type_traits>

namespace neverd {

/// A signed 128-bit integer as two's complement words: the sum, difference
/// and order of values built from 64-bit integers, and the unsigned view.
class PortableWideUInt;
class PortableWideInt {
public:
  constexpr PortableWideInt() = default;
  template <typename T, typename = std::enable_if_t<std::is_integral_v<T>>>
  constexpr PortableWideInt(T Value) // NOLINT(google-explicit-constructor)
      : Low(static_cast<uint64_t>(Value)),
        High(std::is_signed_v<T> && Value < 0 ? -1 : 0) {}

  friend constexpr PortableWideInt operator+(PortableWideInt A,
                                             PortableWideInt B) {
    PortableWideInt R;
    R.Low = A.Low + B.Low;
    R.High = static_cast<int64_t>(static_cast<uint64_t>(A.High) +
                                  static_cast<uint64_t>(B.High) +
                                  (R.Low < A.Low ? 1 : 0));
    return R;
  }
  friend constexpr PortableWideInt operator-(PortableWideInt A,
                                             PortableWideInt B) {
    PortableWideInt R;
    R.Low = A.Low - B.Low;
    R.High = static_cast<int64_t>(static_cast<uint64_t>(A.High) -
                                  static_cast<uint64_t>(B.High) -
                                  (A.Low < B.Low ? 1 : 0));
    return R;
  }
  PortableWideInt &operator+=(PortableWideInt B) { return *this = *this + B; }
  PortableWideInt &operator-=(PortableWideInt B) { return *this = *this - B; }

  friend constexpr bool operator==(PortableWideInt A, PortableWideInt B) {
    return A.High == B.High && A.Low == B.Low;
  }
  friend constexpr bool operator!=(PortableWideInt A, PortableWideInt B) {
    return !(A == B);
  }
  friend constexpr bool operator<(PortableWideInt A, PortableWideInt B) {
    return A.High != B.High ? A.High < B.High : A.Low < B.Low;
  }
  friend constexpr bool operator>(PortableWideInt A, PortableWideInt B) {
    return B < A;
  }
  friend constexpr bool operator<=(PortableWideInt A, PortableWideInt B) {
    return !(B < A);
  }
  friend constexpr bool operator>=(PortableWideInt A, PortableWideInt B) {
    return !(A < B);
  }

  /// The low 64 bits, as a conversion to a 64-bit integer keeps them.
  template <typename T, typename = std::enable_if_t<std::is_integral_v<T>>>
  explicit constexpr operator T() const {
    return static_cast<T>(Low);
  }
  explicit constexpr operator PortableWideUInt() const;

private:
  friend class PortableWideUInt;
  uint64_t Low = 0;
  int64_t High = 0;
};

/// An unsigned 128-bit integer: the same words read without a sign.
class PortableWideUInt {
public:
  constexpr PortableWideUInt() = default;
  template <typename T, typename = std::enable_if_t<std::is_integral_v<T>>>
  constexpr PortableWideUInt(T Value) // NOLINT(google-explicit-constructor)
      : Low(static_cast<uint64_t>(Value)),
        High(std::is_signed_v<T> && Value < 0 ? ~uint64_t{0} : 0) {}

  friend constexpr bool operator==(PortableWideUInt A, PortableWideUInt B) {
    return A.High == B.High && A.Low == B.Low;
  }
  friend constexpr bool operator!=(PortableWideUInt A, PortableWideUInt B) {
    return !(A == B);
  }
  friend constexpr bool operator<(PortableWideUInt A, PortableWideUInt B) {
    return A.High != B.High ? A.High < B.High : A.Low < B.Low;
  }
  friend constexpr bool operator>(PortableWideUInt A, PortableWideUInt B) {
    return B < A;
  }
  friend constexpr bool operator<=(PortableWideUInt A, PortableWideUInt B) {
    return !(B < A);
  }
  friend constexpr bool operator>=(PortableWideUInt A, PortableWideUInt B) {
    return !(A < B);
  }

private:
  friend class PortableWideInt;
  uint64_t Low = 0;
  uint64_t High = 0;
};

constexpr PortableWideInt::operator PortableWideUInt() const {
  PortableWideUInt R;
  R.Low = Low;
  R.High = static_cast<uint64_t>(High);
  return R;
}

#if defined(__SIZEOF_INT128__)
using WideInt = __int128;
using WideUInt = unsigned __int128;
#else
using WideInt = PortableWideInt;
using WideUInt = PortableWideUInt;
#endif

} // namespace neverd

#endif // NEVERD_SUPPORT_WIDEINTEGER_H
