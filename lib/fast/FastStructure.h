//===- FastStructure.h - Control structure of a function ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast route's text needs to know to write a function's blocks
/// as nested statements: which blocks head loops and which blocks a loop
/// holds, which blocks are written inside the branch that alone leads to
/// them, and which are written after the block that dominates them because
/// several paths join there. It decides nothing about meaning: every block
/// is written once, and an edge that the nesting cannot express stays a
/// goto.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTSTRUCTURE_H
#define NEVERD_LIB_FAST_FASTSTRUCTURE_H

#include "FastGraph.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace neverd::fast {

struct FunctionStructure {
  /// By block: the head of the innermost loop that holds it (itself for a
  /// loop's head), or NoBlock.
  std::vector<uint32_t> Loop;
  /// By loop head: the head of the loop around that loop, or NoBlock.
  std::vector<uint32_t> Outer;
  std::vector<uint8_t> HeadsLoop;
  /// By block: the one block all its forward edges come from, or NoBlock
  /// when they come from several or from none.
  std::vector<uint32_t> OnlyFrom;
  /// By block: the blocks written after it, in the graph's order. For a
  /// block: those it dominates where paths join, inside the same loops. For
  /// a loop's head, after the loop: the blocks its loop leads out to.
  std::vector<uint32_t> After;
  std::vector<uint32_t> FirstAfter;
  std::vector<uint32_t> AfterCount;
  std::vector<uint32_t> FirstExit;
  std::vector<uint32_t> ExitCount;
  std::vector<uint32_t> Exits;
  /// By block: written as one of After or Exits rather than inside the
  /// branch that leads to it.
  std::vector<uint8_t> Placed;

  void build(const FunctionGraph &Graph);

  /// Whether the loop \p Head heads holds \p Block.
  bool inLoop(uint32_t Block, uint32_t Head) const {
    for (uint32_t L = Loop[Block]; L != NoBlock; L = Outer[L])
      if (L == Head)
        return true;
    return false;
  }
  llvm::ArrayRef<uint32_t> after(uint32_t Block) const {
    return llvm::ArrayRef<uint32_t>(After).slice(FirstAfter[Block],
                                                 AfterCount[Block]);
  }
  llvm::ArrayRef<uint32_t> exits(uint32_t Head) const {
    return llvm::ArrayRef<uint32_t>(Exits).slice(FirstExit[Head],
                                                 ExitCount[Head]);
  }

private:
  std::vector<uint32_t> Work;
  std::vector<uint32_t> Seen;
  std::vector<std::pair<uint32_t, uint32_t>> Pairs;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTSTRUCTURE_H
