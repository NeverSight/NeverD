//===- ResolverValueSources.h - Where a block's value was set -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Finds, for one register, the point the value each block starts with comes
/// from.  A walk that knows it need not visit the blocks between.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_JUMPTABLE_RESOLVERVALUESOURCES_H
#define NEVERD_IR_LOW_JUMPTABLE_RESOLVERVALUESOURCES_H

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::detail {

/// The end of the last block that may write the register, or the start of the
/// block where different values meet or a value from outside enters.
struct ResolverValueSource {
  int Block = -1;
  bool AtEnd = false;

  bool operator==(const ResolverValueSource &) const = default;
};

/// The blocks \p Roots reach.  Loops aside, a block follows its predecessors.
template <typename Block, typename Consume>
std::optional<std::vector<int>>
resolverBlockOrder(const std::vector<Block> &Blocks,
                   const std::vector<int> &Roots, Consume &&ConsumeWork) {
  std::vector<int> Order;
  if (!ConsumeWork(Blocks.size()))
    return std::nullopt;
  std::vector<bool> Seen(Blocks.size(), false);
  std::vector<std::pair<int, size_t>> Path;
  for (int Root : Roots) {
    if (!ConsumeWork(1))
      return std::nullopt;
    if (Seen[Root])
      continue;
    Seen[Root] = true;
    Path.emplace_back(Root, 0);
    while (!Path.empty()) {
      if (!ConsumeWork(1))
        return std::nullopt;
      const int At = Path.back().first;
      if (Path.back().second == Blocks[At].Succs.size()) {
        Order.push_back(At);
        Path.pop_back();
        continue;
      }
      const int Next = Blocks[At].Succs[Path.back().second++];
      if (Seen[Next])
        continue;
      Seen[Next] = true;
      Path.emplace_back(Next, 0);
    }
  }
  std::reverse(Order.begin(), Order.end());
  return Order;
}

/// One source for every block.  \p Writes says whether a block may leave the
/// register with another value; it, like \p ConsumeWork, may give up.
///
/// A source stays a join once two values were seen there.  A later pass may
/// find both to be one, which only costs the reader a merge of equal values.
template <typename Block, typename WritesRegister, typename Consume>
std::optional<std::vector<ResolverValueSource>>
resolverValueSources(const std::vector<Block> &Blocks,
                     llvm::ArrayRef<int> Order, const std::vector<bool> &IsRoot,
                     WritesRegister &&Writes, Consume &&ConsumeWork) {
  if (!ConsumeWork(Blocks.size()))
    return std::nullopt;
  std::vector<ResolverValueSource> In(Blocks.size());
  // What a block no root reaches ends with stays its own affair.
  std::vector<ResolverValueSource> Out;
  Out.reserve(Blocks.size());
  for (size_t I = 0; I < Blocks.size(); ++I)
    Out.push_back({static_cast<int>(I), true});
  const auto isJoin = [&](int At) {
    return In[At] == ResolverValueSource{At, false};
  };
  std::vector<bool> Passes(Blocks.size(), false);
  for (int At : Order) {
    const std::optional<bool> Written = Writes(At);
    if (!Written)
      return std::nullopt;
    Passes[At] = !*Written;
    if (IsRoot[At])
      In[At] = {At, false};
    if (Passes[At])
      Out[At] = In[At];
  }
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (int At : Order) {
      if (!ConsumeWork(Blocks[At].Preds.size() + 1))
        return std::nullopt;
      if (isJoin(At))
        continue;
      ResolverValueSource Source;
      for (int Pred : Blocks[At].Preds) {
        const ResolverValueSource &From = Out[Pred];
        if (From.Block < 0 || From == Source)
          continue;
        if (Source.Block >= 0) {
          Source = {At, false};
          break;
        }
        Source = From;
      }
      if (Source == In[At])
        continue;
      In[At] = Source;
      if (Passes[At])
        Out[At] = Source;
      Changed = true;
    }
  }
  return In;
}

} // namespace neverd::detail

#endif
