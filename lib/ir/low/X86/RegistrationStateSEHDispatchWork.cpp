//===- RegistrationStateSEHDispatchWork.cpp - SEH dispatch worklist -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Schedules exceptional roots as their reaching frame facts change.

#include "RegistrationStateSolver.h"

#include "llvm/ADT/Hashing.h"

#include <bit>

namespace neverd::registration_state {

void RegistrationStateSolver::queueSEHScopes(
    const Domain &Before, bool Invalid, const SEHBlockJumpEffects *Effects) {
  const bool DispatchAll = Before.Unknown || Invalid;
  const auto &Reaching = DispatchAll ? AllLevels : Before.Levels;
  if (!Before.CanDispatch || !Before.Installed || Reaching.empty() ||
      *Reaching.rbegin() < 0)
    return;
  // dispatchSource shares parent cells, copies the initialized and capture
  // inventories, and forgets values only in the runtime object's cells.
  if (!charge(Before.InitializedFrameBytes.size() +
              Before.JumpCaptures.size() * 14 +
              Before.RuntimeObject.Cells.size() +
              (DispatchAll ? 0 : Reaching.size()) + 1))
    return;
  Domain Snapshot =
      dispatchSource(Before, !Effects || !Effects->RevokeBindings);
  if (Conditional && !KnownCxx && Before.Parent)
    Snapshot.SuspendedParentSP =
        Effects ? Effects->ParentAllocation : parentStackOffset(Before);
  if (Effects && !Snapshot.JumpCaptures.empty()) {
    if (!charge(Snapshot.JumpCaptures.size() *
                (1 + std::bit_width(Effects->Exit.JumpCaptures.size()))))
      return;
    // A fault can follow a write in this block. The callback can borrow only
    // captures that survived the write. A new setjmp at the same physical
    // site can reproduce the same receipt after overwriting the old buffer.
    Snapshot.intersectJumpCaptures(Effects->Exit, Effects->RecapturedAt);
  }
  // A generic root may run after another filter or termination handler.
  // Its borrowed scalar storage is still initialized, but the pre-search
  // value cannot cross callbacks whose writes have not been replayed.
  if (Conditional)
    for (const auto &[Offset, Value] : Conditional->ObjectCells) {
      constexpr auto Width = sizeof(uint32_t);
      if (!charge(Snapshot.Frame.memoryAccessWork(FrameValue::frame(Offset),
                                                  Width) +
                  1))
        return;
      Snapshot.Frame.forgetCellValues(Offset, Width);
    }
  // dispatch replaces this exact cell with the selected root level. Every
  // inherited fact stays in the key, including captures, parent cells and
  // unknown provenance. The same owner projects facts for dispatch itself,
  // so caller registers that the runtime replaces cannot split this key.
  Snapshot.Frame.Cells.erase(*Chain.TryLevelOffset);
  if (DispatchAll && Snapshot.JumpCaptures.empty()) {
    // Every source here reaches the same roots with the same activation and
    // TryLevels. Dispatch replaces their registers and the level cell. Join
    // the remaining parent facts once before applying those replacements.
    Snapshot.Unknown = true;
    if (!UnknownSEHFrameWithoutCaptures) {
      Snapshot.Reached = true;
      UnknownSEHFrameWithoutCaptures = DispatchedSEHFrames.size();
      DispatchedSEHFrames.push_back({std::move(Snapshot), true, {}, {}});
    } else if (!mergeIncoming(
                   DispatchedSEHFrames[*UnknownSEHFrameWithoutCaptures].Source,
                   Snapshot))
      return;
    if (charge(1))
      UnknownSEHFramePending = true;
    return;
  }
  if (!charge(Snapshot.snapshotWork() + 1 +
              2 * std::bit_width(SEHFrameBuckets.size() + 1)))
    return;
  const size_t Hash = llvm::hash_combine(Snapshot.snapshotHash(), Invalid);
  auto &Candidates = SEHFrameBuckets[Hash];
  size_t Index = DispatchedSEHFrames.size();
  for (size_t CandidateIndex : Candidates) {
    const auto &Candidate = DispatchedSEHFrames[CandidateIndex];
    if (!charge(Snapshot.snapshotWork() + Candidate.Source.snapshotWork()))
      return;
    // Hash collisions never merge states. Full equality also keeps a newly
    // added domain field authoritative before its hash is updated.
    if (Candidate.Invalid == Invalid && Candidate.Source == Snapshot) {
      // Both flags belong to the memo key. Its first submission already
      // scheduled every active scope, including while dispatch is pending.
      if (DispatchAll)
        return;
      Index = CandidateIndex;
      break;
    }
  }
  if (Index == DispatchedSEHFrames.size()) {
    DispatchedSEHFrames.push_back({std::move(Snapshot), Invalid, {}, {}});
    Candidates.push_back(Index);
  }
  auto &Memo = DispatchedSEHFrames[Index];
  if (!DispatchAll) {
    for (int32_t Level : Reaching) {
      if (!charge(1 + 2 * std::bit_width(Memo.Levels.size() + 1) +
                  2 * std::bit_width(Memo.Pending.size() + 1)))
        return;
      if (Level >= 0 && !Memo.Levels.count(Level))
        Memo.Pending.insert(Level);
    }
    if (Memo.Pending.empty())
      return;
  }
  if (charge(1 + 2 * std::bit_width(PendingSEHFrames.size() + 1)))
    PendingSEHFrames.insert(Index);
}

void RegistrationStateSolver::flushSEHScopes() {
  if (UnknownSEHFramePending) {
    if (!charge(1))
      return;
    UnknownSEHFramePending = false;
    const auto &Memo = DispatchedSEHFrames[*UnknownSEHFrameWithoutCaptures];
    dispatchSEHScopes(Memo.Source, Memo.Invalid, AllLevels);
  }
  // Exact origins share their pending levels until the next dispatch.
  while (!PendingSEHFrames.empty() && !Exhausted) {
    if (!charge(1))
      return;
    const size_t Index = *PendingSEHFrames.begin();
    PendingSEHFrames.erase(PendingSEHFrames.begin());
    auto &Memo = DispatchedSEHFrames[Index];
    if (Memo.Source.Unknown || Memo.Invalid) {
      dispatchSEHScopes(Memo.Source, Memo.Invalid, AllLevels);
      continue;
    }
    dispatchSEHScopes(Memo.Source, Memo.Invalid, Memo.Pending);
    // Only completed merges can suppress a later identical contribution.
    if (Exhausted || !charge(Memo.Pending.size() + 1))
      return;
    Memo.Levels.insert(Memo.Pending.begin(), Memo.Pending.end());
    Memo.Pending.clear();
  }
}

} // namespace neverd::registration_state
