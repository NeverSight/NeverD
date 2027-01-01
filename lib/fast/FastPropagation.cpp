//===- FastPropagation.cpp - Changes to call facts
//-------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Visit the readers of a changed call fact without scanning unrelated
/// functions once per link of a long call chain.
///
//===----------------------------------------------------------------------===//

#include "FastPropagation.h"

#include <cstdint>
#include <functional>
#include <queue>

namespace neverd::fast {

IndexLists IndexLists::inverted(size_t Count) const {
  IndexLists By;
  By.Ends.assign(Count + 1, 0);
  for (const size_t Index : All)
    if (Index != None)
      ++By.Ends[Index + 1];
  for (size_t I = 0; I < Count; ++I)
    By.Ends[I + 1] += By.Ends[I];
  By.All.resize(By.Ends[Count]);
  std::vector<size_t> Next(By.Ends.begin(), By.Ends.end() - 1);
  for (size_t Item = 0; Item + 1 < Ends.size(); ++Item)
    for (const size_t Index : (*this)[Item])
      if (Index != None)
        By.All[Next[Index]++] = Item;
  return By;
}

void propagateChanges(size_t Count, const IndexLists &Inputs,
                      llvm::function_ref<size_t(size_t)> Update) {
  const IndexLists Readers = Inputs.inverted(Count);
  // The queues together hold at most one entry per step. A reader that
  // comes later sees the change in this scan. An earlier reader, or the
  // step itself on a self-edge, sees it in the next one.
  std::priority_queue<size_t, std::vector<size_t>, std::greater<>> Now, Next;
  std::vector<uint8_t> Queued(Inputs.size());
  const auto Visit = [&](size_t Step, bool First) {
    const size_t Changed = Update(Step);
    if (Changed == IndexLists::None)
      return;
    for (const size_t Reader : Readers[Changed]) {
      if (Queued[Reader] || (First && Reader > Step))
        continue;
      Queued[Reader] = 1;
      (Reader > Step ? Now : Next).push(Reader);
    }
  };
  for (size_t I = 0; I < Inputs.size(); ++I)
    Visit(I, true);
  while (!Next.empty()) {
    Now.swap(Next);
    while (!Now.empty()) {
      const size_t I = Now.top();
      Now.pop();
      Queued[I] = 0;
      Visit(I, false);
    }
  }
}

} // namespace neverd::fast
