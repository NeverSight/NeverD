//===- SEHFrameTouches.h - What statements reach of a frame ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The bytes of a function's frame that its own statements, or those of a
/// Windows SEH callback spelled in it, read, write and hand on.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_STRUCTURE_SEHFRAMETOUCHES_H
#define NEVERD_IR_HIGH_STRUCTURE_SEHFRAMETOUCHES_H

#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/STLExtras.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd::seh_finally {

/// What statements touch of their function's frame: the bytes they read or
/// write directly, by entry-SP displacement and width, and whether the frame's
/// address goes anywhere a load or a store does not take it straight to, such
/// as a variable, a call or memory, where any of it may be read or written.
struct FrameTouches {
  /// A frame address a store keeps in a word of the frame, which leaves for
  /// anywhere else only where something reads that word (foldFilterLists).
  struct Kept {
    int64_t Address;
    int64_t Word;
    uint64_t Size;
  };
  std::vector<std::pair<int64_t, uint64_t>> Bytes;
  /// Those of \ref Bytes that are read.
  std::vector<std::pair<int64_t, uint64_t>> Reads;
  /// Those of \ref Bytes that are written.
  std::vector<std::pair<int64_t, uint64_t>> Writes;
  /// The displacements of the frame addresses that go anywhere else, and of
  /// those a value only the run knows is added to, where the sum starts from.
  std::vector<int64_t> Addresses;
  std::vector<Kept> KeptAddresses;
  /// The frame is reached where this cannot follow.
  bool Lost = false;

  bool escapes() const { return Lost || !Addresses.empty(); }

  bool reads(int64_t At, uint64_t Size) const {
    return llvm::any_of(Reads, [&](const auto &Read) {
      return Read.first < At + static_cast<int64_t>(Size) &&
             At < Read.first + static_cast<int64_t>(Read.second);
    });
  }

  /// Whether this takes the frame address at \p At, kept in a word or not.
  bool takes(int64_t At) const {
    return llvm::is_contained(Addresses, At) ||
           llvm::any_of(KeptAddresses,
                        [&](const Kept &K) { return K.Address == At; });
  }

  bool overlaps(int64_t At, uint64_t Size) const {
    return escapes() || llvm::any_of(Bytes, [&](const auto &Touched) {
             return Touched.first < At + static_cast<int64_t>(Size) &&
                    At < Touched.first + static_cast<int64_t>(Touched.second);
           });
  }
};

/// The variables a function gives frame addresses (`v0 = RSP - 0x38`), as the
/// writer's frame aliases: pointer-width variables, as they print, whose every
/// assignment is the same address of the frame, perhaps through another such
/// variable.  The stack pointer the prologue leaves is one, whichever of its
/// names a use reads, also where a copied tail assigns it again.  A variable
/// assigned anything else is none, and each value it is assigned counts where
/// it is assigned.  \p Definitions receives the aliases' assignments.
std::map<VarKey, int64_t> frameAliases(const std::vector<HighStmt> &Body,
                                       Arch TargetArch,
                                       std::set<const HighStmt *> &Definitions);

/// The distance of \p E from the entry stack pointer, by the name the
/// projections spell the parent's frame from (entryStackPointer), or from a
/// variable \p Aliases gives a fixed distance: past views, by constants added
/// or taken away.
std::optional<int64_t> entryDistance(const HighExpr *E, Arch TargetArch,
                                     const std::map<VarKey, int64_t> &Aliases);

/// What \p Stmts, their clauses' filter values included, touch of their
/// function's frame, in the coordinates the filter folder reads it in, reading
/// \p Aliases' names as the addresses they hold and leaving out their
/// \p Definitions.  Any other name of the stack pointer, such as one a move
/// renamed, reaches the frame where this cannot follow, as does running out of
/// \p Budget, one expression node each.  A call of one of \p Callbacks hands
/// it the frame, which says nothing here: what a callback does with it is for
/// who names it to ask.
FrameTouches frameTouches(const std::vector<HighStmt> &Stmts, Arch TargetArch,
                          const std::map<VarKey, int64_t> &Aliases,
                          const std::set<const HighStmt *> &Definitions,
                          size_t &Budget, const std::set<va_t> &Callbacks = {});

} // namespace neverd::seh_finally

#endif // NEVERD_IR_HIGH_STRUCTURE_SEHFRAMETOUCHES_H
