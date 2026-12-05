//===- RegistrationStateOrder.cpp - PE32 state worklist order ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Schedule ordinary predecessors before continuations shared by CFG roots.
//===----------------------------------------------------------------------===//

#include "RegistrationStateSolver.h"

namespace neverd::registration_state {

bool RegistrationStateSolver::initializeOrder() {
  if (!charge(Function.Blocks.size() + 1))
    return false;
  Order.resize(Function.Blocks.size());
  std::vector<bool> Seen(Function.Blocks.size());
  size_t Next = Function.Blocks.size();
  auto Visit = [&](size_t Root) {
    if (Seen[Root])
      return true;
    std::vector<std::pair<size_t, size_t>> Stack{{Root, 0}};
    Seen[Root] = true;
    while (!Stack.empty()) {
      if (!charge(1))
        return false;
      auto &[Block, Successor] = Stack.back();
      const auto &Edges = Function.Blocks[Block].Succs;
      if (Successor == Edges.size()) {
        // Number on exit across the whole DFS forest. A handler discovered
        // later can still precede the continuation it shares with the parent.
        Order[Block] = --Next;
        Stack.pop_back();
        continue;
      }
      const auto Target = Index.find(Edges[Successor++]);
      // Unreachable malformed edges must not become new analysis roots.
      // transferBlock diagnoses an absent successor if its source is reached.
      if (Target == Index.end() || Seen[Target->second])
        continue;
      Seen[Target->second] = true;
      Stack.emplace_back(Target->second, 0);
    }
    return true;
  };
  // Discover the parent and its handlers first to establish parent ownership.
  // Scheduling uses the same CFG edges regardless of the LowIR vector order.
  if (!Visit(Entries.at(Function.Entry)))
    return false;
  if (SEHControls && !KnownCxx) {
    // An except body is entered as parent code by the checked registration
    // dispatcher. A filter or finally entry alone cannot authorize a parent
    // continuation into an otherwise unreachable callback interior.
    for (const auto &Scope : Chain.Scopes)
      if (!Scope.IsFinally)
        if (auto Handler = Entries.find(Scope.HandlerVA);
            Handler != Entries.end() && !Visit(Handler->second))
          return false;
    if (!charge(Function.Blocks.size()))
      return false;
    for (size_t I = 0; I != Seen.size(); ++I)
      if (Seen[I])
        SEHParentEntries.insert(Function.Blocks[I].StartAddr);
    if (!extendSEHParentOwnership())
      return false;
  }
  for (const auto &[Address, Index] : Entries)
    if (!Visit(Index))
      return false;
  return true;
}

} // namespace neverd::registration_state
