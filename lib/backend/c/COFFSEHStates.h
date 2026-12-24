//===- COFFSEHStates.h - Code behind a jump out of a __try ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// With `-fasync-exceptions` Clang works out which `__try` guards a block from
/// the blocks that lead to it: a `__try` starts its own state, and only its
/// end, an `__except` and a `__finally` give the state around it back.  A
/// jump out of a `__try` with an `__except` takes that `__try`'s state along,
/// so a fault in the code it leads to runs the `__except`, unless another way
/// brings the right state: the lowest one wins.
///
/// A complete `__try` gives the state around it back whatever came in, so an
/// empty one where such a jump lands puts the code there right.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_COFFSEHSTATES_H
#define NEVERD_LIB_BACKEND_C_COFFSEHSTATES_H

#include "COFFSEHTransfer.h"

#include "llvm/ADT/SmallVector.h"

#include <vector>

namespace neverd::c_stub {

/// The code of a printed function in points, and how control runs between
/// them in the state Clang takes it to have.
class SEHStateFlow {
public:
  /// Add a point; \p Raises says whether running it may raise an exception.
  unsigned add(bool Raises = false);
  /// C enters \p Point in the right state: the function, a `__try`, an
  /// `__except` or a `__finally` begins there.
  void enter(unsigned Point) { Entries.push_back(Point); }
  /// Control goes on at \p To, and with \p LeavesATry by a jump out of an
  /// `__except`'s `__try`.
  void go(unsigned From, unsigned To, bool LeavesATry = false);
  /// The points such jumps lead to, in their order, that need the state put
  /// right before them: nothing brings them the right one, and code that may
  /// raise lies behind them.
  std::vector<unsigned> landings() const;

private:
  struct Point {
    llvm::SmallVector<unsigned, 2> Next;
    bool Raises = false;
    bool Landing = false;
  };
  std::vector<Point> Points;
  std::vector<unsigned> Entries;
};

/// Print what puts the state right at such a landing.
void writeSEHStateReset(llvm::raw_ostream &OS, int Indent);

} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_COFFSEHSTATES_H
