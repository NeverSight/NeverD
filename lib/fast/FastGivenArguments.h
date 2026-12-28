//===- FastGivenArguments.h - What calls show of parameters ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the callers of a function show of its parameters. A function that
/// only stores a parameter or passes it on reads a whole register and says
/// nothing of its type. A caller does that gives it a string of the image.
/// So do all of its callers together where the convention has them widen a
/// narrower argument to the register: each then gives it a number no larger
/// than that argument, and the ones that cut a value to it, or read one of
/// its size from memory, did so for the argument.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTGIVENARGUMENTS_H
#define NEVERD_LIB_FAST_FASTGIVENARGUMENTS_H

#include "FastSummary.h"
#include "FastValue.h"

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace neverd::fast {

/// Whether what calls a function of \p Image is read wherever the function
/// is, but for one that calls nothing. On AArch64 a page of one function is
/// read with the functions it calls alone, and says what the whole text does.
inline bool readsCallers(const BinaryImage &Image) {
  return Image.Arch != Arch::AArch64;
}

/// What a call of a function of the image gives it in the integer argument
/// register at Position.
struct GivenArgument {
  /// How the caller comes by it.
  enum class Origin : uint8_t {
    /// In a way that says nothing of the argument's type.
    Any,
    /// It names a string of the image.
    String,
    /// It names another number.
    Constant,
    /// It cuts a wider value to as many bytes.
    Cut,
    /// It reads as many bytes from memory.
    Read,
    /// It was itself given it in the register at position Own.
    Parameter,
  };
  va_t To;
  uint8_t Position;
  /// The low bytes of the register that hold it, the others being zero: one,
  /// two, or zero where it may take more.
  uint8_t Bytes = 0;
  Origin By = Origin::Any;
  uint8_t Own = 0;

  auto operator<=>(const GivenArgument &) const = default;
};

/// Sets the width of \p V, and how a caller that gives it comes by it, in
/// \p Given.
void describeGiven(const ValueGraph &Values, Value V, GivenArgument &Given);

/// Leaves in \p Given, in order, each argument at most twice: how often a
/// function gives another the same is not asked beyond that.
void sortGiven(llvm::SmallVectorImpl<GivenArgument> &Given);

/// What the callers of each of \p Count functions show together. \p Given has
/// the arguments the calls of a function give, sorted; \p Defined finds the
/// function at an address, or answers with a number past the last; and
/// \p Closed says of one whether the calls Given has are all its callers.
std::vector<GivenFacts>
settleGiven(size_t Count,
            llvm::function_ref<llvm::ArrayRef<GivenArgument>(size_t)> Given,
            llvm::function_ref<size_t(va_t)> Defined,
            llvm::function_ref<bool(size_t)> Closed);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTGIVENARGUMENTS_H
