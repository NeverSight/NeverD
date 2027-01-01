//===- FastGraph.h - Blocks of an explored function -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The blocks and edges of one explored function: runs of instructions that
/// execute together, cut where control can enter or leave.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTGRAPH_H
#define NEVERD_LIB_FAST_FASTGRAPH_H

#include "FastExplore.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace neverd::fast {

inline constexpr uint32_t NoBlock = UINT32_MAX;

/// The index is explicit because a guard may exclude interior cases.
struct JumpCase {
  va_t Target;
  uint32_t Index;
  /// WalkTarget::LowBit.
  bool LowBit = false;
  bool operator==(const JumpCase &) const = default;
};

using JumpCases = std::pair<va_t, std::vector<JumpCase>>;

struct Block {
  /// Its instructions: Count of them from First in the explored function's
  /// address-ordered list.
  uint32_t First = 0;
  uint32_t Count = 0;
  /// Where its last instruction's jump goes, and where control goes when
  /// that instruction falls through. NoBlock for an edge that leaves the
  /// function or does not exist.
  uint32_t Taken = NoBlock;
  uint32_t Next = NoBlock;
  /// The cases of a computed jump: CaseCount blocks from FirstCase in
  /// FunctionGraph::Cases.
  uint32_t FirstCase = 0;
  uint32_t CaseCount = 0;
  /// Its predecessors: PredCount blocks from FirstPred in
  /// FunctionGraph::Preds.
  uint32_t FirstPred = 0;
  uint32_t PredCount = 0;
  /// Its place in Order, or NoBlock when no path from an entry reaches it.
  uint32_t OrderIndex = NoBlock;
  /// The block every path to it passes last, or NoBlock for a block paths
  /// start at: the entry, and where unwinding enters.
  uint32_t Dominator = NoBlock;
  /// Unwinding enters the function here.
  bool ExceptionEntry = false;
  /// As a landing pad of a table of call sites
  /// (ExploredFunction::LandingRanges).
  bool LandingPad = false;
  /// Paths a graph of only the way to one block leaves out lead here
  /// (FunctionGraph::wayTo()): it has no predecessors, as what they bring is
  /// not known, and the block before it on the way is its dominator.
  bool Joined = false;
};

struct FunctionGraph {
  /// Blocks by address.
  std::vector<Block> Blocks;
  std::vector<uint32_t> Preds;
  std::vector<uint32_t> Cases;
  std::vector<uint32_t> CaseIndices;
  /// The reachable blocks in reverse post-order from the entry, then from
  /// each exception entry no earlier block reaches.
  std::vector<uint32_t> Order;
  /// Order, but for the blocks only exception entries reach, where two or
  /// more such entries lead to them: those in reverse post-order from the
  /// entries taken together, with an edge from each block to every landing
  /// pad that covers a call of it, so that a block two entries lead to comes
  /// after both and a pad after the calls it covers. Empty where it would
  /// be Order.
  std::vector<uint32_t> EvaluationOrder;
  uint32_t Entry = NoBlock;
  /// Every predecessor of a reachable block precedes it in Order.
  bool Topological = false;

  /// Gives \p Visit each array of the graph. The rest of it is Entry and
  /// Topological.
  template <typename Fn> void eachArray(Fn Visit) {
    Visit(Blocks);
    Visit(Preds);
    Visit(Cases);
    Visit(CaseIndices);
    Visit(Order);
    Visit(EvaluationOrder);
  }

  /// Outcome of a conditional branch with a constant condition.
  struct Choice {
    uint32_t Id;
    bool Taken;
  };

  /// Cuts \p Function into blocks. \p CaseTargets lists, for each computed
  /// jump that has cases, its instruction address and the addresses its
  /// cases start at. A checker can isolate gaps to test the complete
  /// instructions on either side without executing the gap.
  /// When rebuilding the same graph after evaluation, \p Selected
  /// restricts edges without changing which instructions form each block.
  void build(const ExploredFunction &Function,
             llvm::ArrayRef<JumpCases> CaseTargets, bool SplitGaps = false,
             llvm::ArrayRef<Choice> Selected = {});

  /// Takes from \p Whole only the way to the end of its block \p Last: that
  /// block and those every path to it passes, back over \p Instructions of
  /// their instructions at least. A block other paths lead to as well has no
  /// predecessor there: an evaluation is quick, and finds nothing by what is
  /// left out that one of the whole would not find. False where all of it
  /// from the entry fits.
  bool wayTo(const FunctionGraph &Whole, uint32_t Last, size_t Instructions);

  /// Restore the derived dominator links after unpacking the graph.
  void indexDominators();

  /// The order an evaluation reads the blocks in, each after its
  /// predecessors but for those whose edges close loops.
  llvm::ArrayRef<uint32_t> evaluationOrder() const {
    return EvaluationOrder.empty() ? llvm::ArrayRef<uint32_t>(Order)
                                   : llvm::ArrayRef<uint32_t>(EvaluationOrder);
  }
  llvm::ArrayRef<uint32_t> preds(const Block &B) const {
    return llvm::ArrayRef<uint32_t>(Preds).slice(B.FirstPred, B.PredCount);
  }
  llvm::ArrayRef<uint32_t> cases(const Block &B) const {
    return llvm::ArrayRef<uint32_t>(Cases).slice(B.FirstCase, B.CaseCount);
  }
  /// Whether every path to \p B passes \p A. A block dominates itself.
  bool dominates(uint32_t A, uint32_t B) const {
    const uint32_t Stop = Blocks[A].OrderIndex;
    if (B != NoBlock && Blocks[B].OrderIndex == NoBlock)
      return A == B;
    while (B != NoBlock && Blocks[B].OrderIndex > Stop)
      B = towardDominator(B, Stop);
    return A == B;
  }
  /// Calls \p Visit with each successor of \p B, a case once for each time
  /// the jump names it.
  template <typename Fn> void forEachSuccessor(const Block &B, Fn Visit) const {
    if (B.Taken != NoBlock)
      Visit(B.Taken);
    if (B.Next != NoBlock)
      Visit(B.Next);
    for (uint32_t Case : cases(B))
      Visit(Case);
  }

private:
  void indexDominator(uint32_t Id);
  void resolveIrreducible(llvm::ArrayRef<uint32_t> Preorder);

  /// Move up without skipping the block at \p Stop.
  uint32_t towardDominator(uint32_t Id, uint32_t Stop) const {
    if (Id >= DominatorJumps.size())
      return Blocks[Id].Dominator;
    const uint32_t Jump = DominatorJumps[Id];
    if (Jump != NoBlock && Blocks[Jump].OrderIndex >= Stop)
      return Jump;
    return Blocks[Id].Dominator;
  }

  std::vector<uint8_t> Leader;
  std::vector<uint32_t> BlockOf;
  std::vector<uint32_t> Stack;
  std::vector<uint32_t> DominatorJumps;
  std::vector<uint8_t> Seen;
  /// Each block whose calls a landing pad covers, with the pad; and by
  /// block, whether it is a pad that covers a call of a block only
  /// exception entries reach.
  std::vector<std::pair<uint32_t, uint32_t>> Covering;
  std::vector<uint8_t> Awaited;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTGRAPH_H
