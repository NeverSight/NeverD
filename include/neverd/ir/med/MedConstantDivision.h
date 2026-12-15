//===- MedConstantDivision.h - Divisions by constants in MedIR -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Compilers divide by a constant with a multiplication by a scaled
/// reciprocal, shifts and corrections for the dividend's sign.
/// recoverConstantDivisions states such a value as the division or remainder
/// it computes where its arithmetic equals that operation for every value of
/// the dividend: the operations are read exactly, as a Form of one integer,
/// and prove() decides the equality; no constant is matched by its value.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDCONSTANTDIVISION_H
#define NEVERD_IR_MED_MEDCONSTANTDIVISION_H

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <optional>

namespace neverd {

struct MedFunc;

namespace constant_division {

/// The width of every number of a Form: a 64-bit dividend times a 65-bit
/// multiplier, scaled by the shifts after it, stays far inside it.
inline constexpr unsigned kBits = 512;

/// Where x lies: below zero, at zero or above it.  A computation's
/// corrections for the dividend's sign take one value in each region.
enum Region : unsigned { Below, Zero, Above, Regions };

/// A value of one integer x, as the integers compute it, with r the Region
/// of x and y = floor(x / 2^Pre):
///
///   Scale * floor((Slope * y + Inner[r]) / 2^Shift) + Linear * x + Outer[r]
///
/// A zero Scale has no floor term, and then Slope, Inner, Shift and Pre are
/// zero.  Every number is kBits wide and signed.
struct Form {
  llvm::APInt Scale{kBits, 0}, Slope{kBits, 0}, Linear{kBits, 0};
  llvm::APInt Inner[Regions] = {llvm::APInt(kBits, 0), llvm::APInt(kBits, 0),
                                llvm::APInt(kBits, 0)};
  llvm::APInt Outer[Regions] = {llvm::APInt(kBits, 0), llvm::APInt(kBits, 0),
                                llvm::APInt(kBits, 0)};
  unsigned Shift = 0;
  unsigned Pre = 0;

  bool hasFloor() const { return !Scale.isZero(); }
  /// Whether the value is one number in each region.
  bool isRegionConstant() const { return !hasFloor() && Linear.isZero(); }
  /// Whether the floor terms of this and \p Other are one term.
  bool sameFloor(const Form &Other) const;
  bool operator==(const Form &Other) const;
};

/// An inclusive interval of integers.
struct Bounds {
  llvm::APInt Low{kBits, 0}, High{kBits, 0};
};

/// The number \p Value at width kBits.
llvm::APInt number(int64_t Value);

/// x itself.
Form leaf();
/// The constant \p Value.
Form constant(const llvm::APInt &Value);
/// A + B, where their floor terms are one or one of them has none.
std::optional<Form> add(const Form &A, const Form &B);
/// A * K.
Form scale(const Form &A, const llvm::APInt &K);
/// floor(A / 2^R), where the floor term stays a single one.
std::optional<Form> floorShift(const Form &A, unsigned R);
/// 1 where A is below zero and 0 elsewhere, for x in [Low, High], where
/// that depends on x's Region alone.
std::optional<Form> negative(const Form &A, const llvm::APInt &Low,
                             const llvm::APInt &High);
/// The part of [Low, High] in \p R; Low above High where it holds none.
Bounds regionOf(Region R, const llvm::APInt &Low, const llvm::APInt &High);
/// An interval holding A for every x in [Low, High]: exact where A is a
/// floor term of x alone or such a term plus or less x, wider otherwise.
Bounds bounds(const Form &A, const llvm::APInt &Low, const llvm::APInt &High);
/// The value of \p A at \p X.
llvm::APInt evaluate(const Form &A, const llvm::APInt &X);

/// What a Form computes of x where it is a C operation on x.
struct Division {
  /// The divisor, below zero only for a dividend that can be negative.
  llvm::APInt Divisor{kBits, 0};
  /// x % Divisor rather than x / Divisor.
  bool Remainder = false;
};

/// The C division or remainder (truncating, as C's are) \p A computes for
/// every x in [Low, High], if it computes one; a divisor below zero only
/// where \p NegativeDivisor allows one.
std::optional<Division> prove(const Form &A, const llvm::APInt &Low,
                              const llvm::APInt &High, bool NegativeDivisor);

} // namespace constant_division

/// States each integer value of \p Func that a constant division or
/// remainder of one value computes, as prove() shows, as that INT_DIV,
/// INT_SDIV, INT_REM or INT_SREM of the value; a value wider than the
/// dividend extends the operation's result, which a new temporary from
/// \p NewTempId holds (by default, one past every temporary \p Func
/// names).  A function LowToMed kept without SSA is left as it is.
/// Returns whether any operation changed; the ones the old computation
/// leaves unread remain for dead code elimination.
bool recoverConstantDivisions(MedFunc &Func,
                              llvm::function_ref<int()> NewTempId = nullptr);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDCONSTANTDIVISION_H
