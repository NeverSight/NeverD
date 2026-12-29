//===- MedLiveValues.h - The values an effect comes from --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Code a compiler did not optimize computes values that come to nothing: it
/// keeps them in variables nobody reads again, or goes on to the same place
/// whichever way a comparison turns out.  Each of them has a reader, yet no
/// effect of the function depends on it, and an optimizer drops it with
/// everything it was computed from.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_PASS_MEDLIVEVALUES_H
#define NEVERD_LIB_IR_MED_PASS_MEDLIVEVALUES_H

#include "neverd/Common.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedProbingLoads.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

struct TargetRegInfo;

/// Finds the values of a function whose calls and returns are settled that
/// one of its effects comes from.
///
/// An operation that does more than compute its output reads its inputs
/// (readsInputsForEffect), but for two kinds.  A store into the function's own
/// frame reads them where a load it reaches is live itself.  A branch reads
/// its condition where its ways come to different effects, or bring different
/// values to a join that is live; blocks that do the same and go on to the
/// same place are one effect.  A branch that matters is an effect to those
/// before it.
///
/// What it cannot settle it calls dead.  A load that counts as unread without
/// being so prints as a volatile access; one that counts as read without
/// being so loses its fault.
class LiveValues {
public:
  /// \p CallbackReads is what the filters and handlers of the function read
  /// of its frame (frameReadsByCallbacks).  Where it is null they may read
  /// all of it.
  LiveValues(MedFunc &Func, Arch TheArch, BinaryFormat Format,
             const FrameByteRuns *CallbackReads);

  bool contains(const MedVar &V) const {
    return V.Id >= 0 && Live.contains({V.Id, V.SSAVer});
  }

  /// \p Op of \p Block happens for its own sake, whatever comes of its output.
  void keep(const MedBlock &Block, const MedOp &Op);

private:
  using ValueId = std::pair<int, int>;
  /// Reserves negative ids, which name no definition.
  struct ValueIdInfo : llvm::DenseMapInfo<ValueId> {
    static constexpr ValueId getEmptyKey() { return {-1, -1}; }
    static constexpr ValueId getTombstoneKey() { return {-2, -2}; }
  };

  /// The first block on a way that does something, or that joins live values.
  /// Of blocks that do the same it is the first; there From is the first of
  /// the blocks that bring the join the same values.
  struct Landing {
    size_t Block;
    size_t From;
    bool operator==(const Landing &) const = default;
  };
  /// Where the ways from a point come to: nowhere, to one landing or to
  /// several.
  struct Landings {
    std::optional<Landing> Only;
    bool Several = false;
    bool none() const { return !Only && !Several; }
    void add(const Landings &Other);
    bool operator==(const Landings &) const = default;
  };

  struct Block {
    const MedBlock *Body = nullptr;
    llvm::SmallVector<size_t, 2> Before, After;
    /// The branch that chooses among After, and whether it matters.
    const MedOp *Choice = nullptr;
    bool Chooses = false;
    /// Whether something in the block happens for its own sake.
    bool Acts = false;
    llvm::SmallVector<const PhiNode *, 2> LiveJoins;
    /// For each block of Before, the first that brings LiveJoins the same
    /// values; empty where all do.
    llvm::SmallVector<size_t, 2> Same;
    /// The first block that does the same as this one (findSame).
    size_t Twin = 0;
    Landings Next;
  };

  void read(const MedVar &V);
  void readInputs(const MedOp &Op);
  void act(size_t At);
  /// The branch at the end of \p Body, if all its ways are among its
  /// successors.
  const MedOp *choiceOf(const MedBlock &Body) const;
  /// What \p V is a copy of, or what the twin of its block computes for it.
  MedVar sourceOf(MedVar V) const;
  /// Whether \p Op does more than compute a value for others: it has an effect
  /// or leaves what the function returns in its register.
  bool isDeed(const MedOp &Op) const;
  /// What \p Body does but compute values and go on.
  llvm::SmallVector<const MedOp *> deeds(const MedBlock &Body) const;
  class Comparison;
  /// Whether blocks \p A and \p B, which go on one way, do the same and go to
  /// the same place.  If so, notes what they bring there alike.
  bool findSame(size_t A, size_t B);
  void findTwins();
  void compareJoins(Block &At) const;
  Landings along(size_t From, size_t To) const;
  Landings ownLanding(size_t B) const;
  /// Whether the ways from block \p B come to different landings, as far as
  /// the landings found last tell.
  bool choosesNow(size_t B) const;
  void findLandings();
  /// Follow what is live to all it comes from.
  void settle();

  const MedFunc &Func;
  const TargetRegInfo &TRI;
  std::vector<Block> Blocks;
  llvm::DenseMap<int, size_t> Positions;
  llvm::DenseMap<ValueId, llvm::SmallVector<const MedOp *, 1>, ValueIdInfo>
      Definitions;
  llvm::DenseMap<ValueId, std::pair<const PhiNode *, size_t>, ValueIdInfo>
      Joins;
  llvm::DenseMap<const MedOp *, const MedCallInfo *> Calls;
  /// What may stand in a register the function returns a result in.
  llvm::DenseSet<ValueId, ValueIdInfo> Returned;
  /// For a value of a block with a twin, the value of the twin.
  llvm::DenseMap<ValueId, MedVar, ValueIdInfo> Alike;
  /// The stores each load may read back, with their blocks.
  llvm::DenseMap<const MedOp *,
                 llvm::SmallVector<std::pair<const MedOp *, size_t>, 2>>
      ReadBack;
  llvm::DenseSet<const MedOp *> LiveStores;
  llvm::DenseSet<ValueId, ValueIdInfo> Live;
  std::vector<ValueId> Worklist;
  /// Whether a block came to act or to join live values since the last look
  /// at the branches.
  bool Stale = true;
  size_t Rounds = 0;
};

} // namespace neverd

#endif // NEVERD_LIB_IR_MED_PASS_MEDLIVEVALUES_H
