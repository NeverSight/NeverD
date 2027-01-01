//===- CFGBuilderBlocks.cpp - Basic-block formation ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Turns the decoded instruction map into basic blocks: cutting blocks at
/// conditional fall-throughs, materializing the blocks between consecutive
/// boundaries, wiring ordinary successor and predecessor edges, and
/// renumbering so the function entry is block 0.  Exceptional edges are added
/// in CFGBuilderException.cpp; see CFGBuilder.cpp for the exploration that
/// produces the instructions.
///
//===----------------------------------------------------------------------===//

#include "X86/RegistrationDisplayFrame.h"
#include "X86/RegistrationJumpRuntime.h"
#include "X86/RegistrationSEHControl.h"
#include "X86/RegistrationTryLevel.h"

#include "neverd/decode/SPU/Instruction.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/COFF/COFFCxxEpilogue.h"
#include "neverd/loader/COFF/COFFSEH4Entry.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <vector>

namespace neverd {

static va_t runtimeFallthrough(const BinaryImage *Image, va_t PhysicalEnd) {
  if (Image && Image->Arch == Arch::SPU && PhysicalEnd == spu::kLocalStoreBytes)
    return 0;
  if (Image)
    if (const auto &Kernel = Image->AArch64LinuxKernel)
      if (const auto At = Kernel->ReplacementContinuations.find(PhysicalEnd);
          At != Kernel->ReplacementContinuations.end())
        return At->second;
  return PhysicalEnd;
}

std::set<va_t> detail::refineRelocationRootSuppressionOwners(
    std::set<va_t> Owners, const SuppressionOwnerReachabilityQuery &Query,
    size_t MaxRounds) {
  size_t Rounds = 0;
  for (;;) {
    const std::set<va_t> Reachable = Query(Owners);
    std::set<va_t> Verified;
    std::set_intersection(Owners.begin(), Owners.end(), Reachable.begin(),
                          Reachable.end(),
                          std::inserter(Verified, Verified.end()));
    if (Verified == Owners)
      return Owners;
    Owners = std::move(Verified);
    if (++Rounds < MaxRounds)
      continue;
    Owners.clear();
    (void)Query(Owners);
    return Owners;
  }
}

void detail::mergeRelativeRelocationRootSources(
    const std::vector<std::pair<va_t, va_t>> &SortedSources,
    const std::set<va_t> &Roots, std::map<va_t, std::set<va_t>> &RootSources) {
  for (va_t Root : Roots) {
    const auto Begin = std::lower_bound(
        SortedSources.begin(), SortedSources.end(), Root,
        [](const std::pair<va_t, va_t> &Source, va_t Candidate) {
          return Source.first < Candidate;
        });
    const auto End = std::upper_bound(
        Begin, SortedSources.end(), Root,
        [](va_t Candidate, const std::pair<va_t, va_t> &Source) {
          return Candidate < Source.first;
        });
    for (auto It = Begin; It != End; ++It)
      RootSources[Root].insert(It->second);
  }
}

void CFGBuilder::splitBlocks() {
  const ExceptionFunction *EH =
      CurrentImg ? registration_state::installedRegistration(*CurrentImg,
                                                             CurrentFuncEntry)
                 : nullptr;
  const bool Registration =
      CurrentImg && CurrentImg->Arch == Arch::X86 && EH && EH->Registration;
  // A table can name a range bound inside an instruction: clang-cl ends an
  // x64 SEH range one byte past its last call's return address. The runtime
  // protects an instruction whose address lies in the range, so a block ends
  // after the instruction holding such a bound.
  std::vector<va_t> SEHBounds;
  if (CurrentImg)
    if (const ExceptionFunction *Fn =
            CurrentImg->ExceptionMetadata.findFunction(CurrentFuncEntry);
        Fn && Fn->SEH)
      for (const SEHScopeRecord &Scope : Fn->SEH->Scopes)
        if (const auto Range =
                getSemanticSEHGuardedRange(Scope, CurrentImg->Arch, *Fn)) {
          SEHBounds.push_back(Range->Begin);
          SEHBounds.push_back(Range->End);
          if (const auto Call = unguardedLastCall(Scope))
            BlockStarts.insert(*Call);
        }
  llvm::sort(SEHBounds);
  for (auto Next = Insns.begin(); Next != Insns.end();) {
    auto &[Addr, Rec] = *Next++;
    if (const auto Bound =
            std::upper_bound(SEHBounds.begin(), SEHBounds.end(), Addr);
        Bound != SEHBounds.end() && *Bound < Addr + Rec.Size)
      BlockStarts.insert(Addr + Rec.Size);
    // x86 can enter after a prefix or in an immediate. Each decoded stream
    // falls through at its own instruction end, not the next address in the
    // instruction map. Split the convergence points before forming blocks.
    // Insns is an ordered map, so the advanced iterator is its upper bound.
    if (Next != Insns.end() && Next->first < Addr + Rec.Size) {
      BlockStarts.insert(Next->first);
      if (Insns.count(Addr + Rec.Size))
        BlockStarts.insert(Addr + Rec.Size);
    }
    if (Rec.IsRet && !Rec.IsCond && !CurrentLandingPadRanges.empty() &&
        unwindsIntoCurrentLandingPadBefore(Addr))
      splitLandingPadRestore(Addr);
    // A link-producing transfer can publish the next instruction as a code
    // pointer. Like a conditional fallthrough, it needs a block identity.
    if ((Rec.IsBranch && Rec.IsCond) ||
        ((Rec.IsCall || Rec.IsBranch) &&
         std::any_of(Rec.Ops.begin(), Rec.Ops.end(),
                     [NextVA = Addr + Rec.Size](const LowOp &Op) {
                       return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                              Op.Inputs[0].Provenance ==
                                  ConstantAddressProvenance::CodeAddress &&
                              Op.Inputs[0].Offset == NextVA;
                     })))
      BlockStarts.insert(Addr + Rec.Size);
    if (Registration &&
        std::any_of(Rec.Ops.begin(), Rec.Ops.end(), [](const LowOp &Op) {
          return Op.Opcode == NdOp::STORE &&
                 Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS;
        }))
      BlockStarts.insert(Addr + Rec.Size);
    if (Registration &&
        (registration_state::stateStoreCandidate(*EH->Registration, Rec.Ops) ||
         registration_state::constantStateStore(*EH->Registration, Rec.Ops)))
      BlockStarts.insert(Addr + Rec.Size);
    if (Registration && EH->Cxx && Rec.IsCall && !Rec.IsIndirect &&
        coff_loader::getCheckedX86CxxEpilogueCall(*CurrentImg, *EH, Addr))
      BlockStarts.insert(Addr + Rec.Size);
    if (Registration && !EH->Cxx && Rec.IsCall && !Rec.IsIndirect &&
        !Rec.IsCond && !Rec.IsRet && !Rec.IsInstructionGuard &&
        coff_loader::getCheckedX86SEH4EpilogueCall(*CurrentImg, *EH, Addr))
      BlockStarts.insert(Addr + Rec.Size);
    // A handler or `__finally` body that goes on in the function itself first
    // takes back the function's stack, `mov esp, [ebp + k]`: the code from
    // there on is the function's, not the handler's, so it starts a block.
    if (Registration && !EH->Cxx &&
        (EH->Encoding == ExceptionEncoding::X86ScopeTableEH3 ||
         EH->Encoding == ExceptionEncoding::X86ScopeTableEH4) &&
        Rec.Mode == InstructionMode::Default &&
        (Rec.Size == 3 || Rec.Size == 6))
      if (const uint8_t *Code = CurrentImg->readVA(Addr, Rec.Size);
          Code && Code[0] == 0x8B && Code[1] == (Rec.Size == 3 ? 0x65 : 0xA5))
        BlockStarts.insert(Addr);
    if (Registration && !EH->Cxx &&
        (EH->Encoding == ExceptionEncoding::X86ScopeTableEH3 ||
         EH->Encoding == ExceptionEncoding::X86ScopeTableEH4) &&
        Rec.IsCall && !Rec.IsCond && !Rec.IsRet && !Rec.IsIndirect &&
        !Rec.IsNoReturnCall && !Rec.IsInstructionGuard &&
        Rec.Mode == InstructionMode::Default &&
        Rec.TargetMode == LowInstructionTargetMode::Preserve &&
        (registration_state::isSEHJumpRuntimeInstruction(*CurrentImg, Addr,
                                                         Rec.Size, Rec.Ops) ||
         registration_state::isSEHFinallyCallInstruction(
             *CurrentImg, *EH->Registration, Addr, Rec.Size, Rec.Ops)))
      BlockStarts.insert(Addr + Rec.Size);
  }
}

void CFGBuilder::normalizeEntryBlock(LowFunc &Func) {
  if (Func.Blocks.empty())
    return;

  va_t EntryPC = Func.Entry;
  if (CurrentImg && CurrentImg->AArch64LinuxKernel &&
      CurrentImg->AArch64LinuxKernel->TrampVectors == Func.Entry &&
      CurrentImg->AArch64LinuxKernel->vectorEnd(*CurrentImg, Func.Entry))
    EntryPC += AArch64LinuxKernelMetadata::UserVectorOffset;
  auto EntryIt = std::find_if(
      Func.Blocks.begin(), Func.Blocks.end(),
      [&](const LowBlock &Blk) { return Blk.StartAddr == EntryPC; });
  if (EntryIt == Func.Blocks.end())
    llvm::report_fatal_error("CFGBuilder: function entry block is missing");

  const size_t EntryIndex =
      static_cast<size_t>(std::distance(Func.Blocks.begin(), EntryIt));
  const size_t NumBlocks = Func.Blocks.size();
  // rebuildBlocks assigns IDs in address order before linking. Only
  // blocks before the entry move up one slot. Validate the old IDs
  // and edges even when the permutation is the identity.
  const auto NewID = [&](int Old) {
    const size_t Id = static_cast<size_t>(Old);
    return Id == EntryIndex ? 0 : static_cast<int>(Id + (Id < EntryIndex));
  };
  const auto Remap = [&](std::vector<int> &Edges) {
    for (int &Id : Edges) {
      if (Id < 0 || static_cast<size_t>(Id) >= NumBlocks)
        llvm::report_fatal_error("CFGBuilder: invalid block edge");
      Id = NewID(Id);
    }
  };
  for (size_t I = 0; I < NumBlocks; ++I) {
    auto &Block = Func.Blocks[I];
    if (Block.Id < 0 || static_cast<size_t>(Block.Id) != I)
      llvm::report_fatal_error("CFGBuilder: invalid block identity");
    Block.Id = NewID(Block.Id);
    Remap(Block.Succs);
    Remap(Block.Preds);
  }
  std::rotate(Func.Blocks.begin(), EntryIt, std::next(EntryIt));
}

void CFGBuilder::prepareRelativeRelocationRootSourceCache() {
  ++RelativeRelocationRootSourceCacheLookupCountForTesting;
  if (!CurrentImg)
    return;
  const size_t SlotCount = CurrentImg->RelCodeRelocSlots.size();
  if (RelativeRelocationRootSourceCachePrepared &&
      RelativeRelocationRootSourceCacheImage == CurrentImg &&
      RelativeRelocationRootSourceCacheArch == CurrentImg->Arch &&
      RelativeRelocationRootSourceCacheMode == CurrentImg->Mode &&
      RelativeRelocationRootSourceCacheSlotCount == SlotCount)
    return;

  RelativeRelocationRootSourceCachePrepared = true;
  RelativeRelocationRootSourceCacheImage = CurrentImg;
  RelativeRelocationRootSourceCacheArch = CurrentImg->Arch;
  RelativeRelocationRootSourceCacheMode = CurrentImg->Mode;
  RelativeRelocationRootSourceCacheSlotCount = SlotCount;
  RelativeRelocationRootSourceCache.clear();
  ++RelativeRelocationRootSourceCacheBuildCountForTesting;

  // The current width-unambiguous producers are ELF x86-64 PC32 and ELF
  // AArch64 PREL32.  Mach-O i386 stores 1/2/4-byte vanilla PC-relative fields
  // in the same width-free set, while future ARM PREL31/REL32 producers need
  // their own decoding contract.  Unsupported formats cache a prepared empty
  // index and conservatively retain every boundary.
  if (!CurrentImg->isELF() ||
      (CurrentImg->Arch != Arch::X64 && CurrentImg->Arch != Arch::AArch64))
    return;

  std::vector<std::pair<va_t, va_t>> Sources;
  Sources.reserve(SlotCount);
  for (va_t Slot : CurrentImg->RelCodeRelocSlots) {
    const uint8_t *Bytes = CurrentImg->readVA(Slot, sizeof(uint32_t));
    if (!Bytes) {
      // One unreadable member makes the global source inventory incomplete.
      // Publishing the readable subset could hide a root whose unexamined
      // slot is an independent source, so disable all relative suppression.
      return;
    }
    const uint32_t Encoded = uint32_t(Bytes[0]) | (uint32_t(Bytes[1]) << 8) |
                             (uint32_t(Bytes[2]) << 16) |
                             (uint32_t(Bytes[3]) << 24);
    const int64_t Displacement = static_cast<int32_t>(Encoded);
    va_t Root = InvalidVA;
    if (Displacement >= 0) {
      const uint64_t Delta = static_cast<uint64_t>(Displacement);
      if (Delta > InvalidVA - Slot)
        continue;
      Root = Slot + Delta;
    } else {
      const uint64_t Delta = static_cast<uint64_t>(-Displacement);
      if (Delta > Slot)
        continue;
      Root = Slot - Delta;
    }
    Root = normalizeCodeAddress(Root, CurrentImg->Arch, CurrentImg->Mode);
    Sources.emplace_back(Root, Slot);
  }
  std::sort(Sources.begin(), Sources.end());
  RelativeRelocationRootSourceCache = std::move(Sources);
}

std::set<va_t> CFGBuilder::provisionalTableOwners(LowFunc &Func) {
  // Only a resolved table can gain ownership here. The instruction walk
  // in rebuildBlocks still handles every root and decides which blocks
  // survive, even when no table was resolved.
  if (ResolvedTableInfo.empty())
    return {};

  // A boundary can name an address recursive descent never decoded: the end
  // of a guarded range an exception table declared, or the fall-through of a
  // conditional branch at the edge of the mapped image.  A block there would
  // carry no instruction and so would stand for nothing, so it is dropped.
  // The entry survives unconditionally — the function is defined by it.
  std::vector<va_t> Starts;
  Starts.reserve(BlockStarts.size());
  // Filtering the ordered BlockStarts set preserves address order.
  for (va_t Start : BlockStarts)
    if (Start == Func.Entry || Insns.count(Start))
      Starts.push_back(Start);

  // Owner reachability needs instruction membership and ordinary edges.
  // Only the last boundary of each provisional block is needed to link its
  // successors. This control view is never published; final blocks
  // materialize all retained boundaries and LowOps after instruction
  // filtering below.
  std::map<va_t, int> AddrToBlock;
  std::map<va_t, int> InsnToBlock;
  for (size_t I = 0; I < Starts.size(); ++I) {
    LowBlock Blk;
    Blk.Id = static_cast<int>(I);
    Blk.StartAddr = Starts[I];

    va_t End = (I + 1 < Starts.size()) ? Starts[I + 1] : InvalidVA;
    const InsnRecord *Last = nullptr;

    for (auto It = Insns.lower_bound(Starts[I]); It != Insns.end(); ++It) {
      if (It->first >= End)
        break;
      // The hint accelerates ordered records; assignment still preserves the
      // last block for repeated or out-of-order record addresses.
      InsnToBlock.insert_or_assign(InsnToBlock.end(), It->second.Addr, Blk.Id);
      Last = &It->second;
      Blk.EndAddr = It->first + It->second.Size;
    }
    if (Last)
      Blk.InstructionBoundaries.push_back(makeInstructionBoundary(*Last, 0));

    AddrToBlock.emplace_hint(AddrToBlock.end(), Starts[I], Blk.Id);
    Func.Blocks.push_back(std::move(Blk));
  }

  linkSuccessors(Func, AddrToBlock);

  // Jump-table targets are discovered speculatively: decoding a case can add
  // a backedge or sibling definition that invalidates the proof which admitted
  // a later slot.  The instruction cache intentionally retains decoded bytes
  // so a subsequently tightened table can be re-evaluated without decoding
  // churn, but the public CFG must not retain blocks reachable only through a
  // stale target.  Keep ordinary reachability from the function's persistent
  // roots (entry, address-taken labels, exception entries) and remap the graph
  // before exceptional edges and jump-table metadata are published.
  std::vector<bool> Reachable(Func.Blocks.size(), false);
  std::queue<int> Worklist;
  auto Flood = [&] {
    while (!Worklist.empty()) {
      const int Block = Worklist.front();
      Worklist.pop();
      for (int Succ : Func.Blocks[Block].Succs)
        if (Succ >= 0 && Succ < static_cast<int>(Func.Blocks.size()) &&
            !Reachable[Succ]) {
          Reachable[Succ] = true;
          Worklist.push(Succ);
        }
    }
  };
  auto IsReachableInsn = [&](va_t Addr) {
    auto It = InsnToBlock.find(Addr);
    return It != InsnToBlock.end() && It->second >= 0 &&
           static_cast<size_t>(It->second) < Reachable.size() &&
           Reachable[It->second];
  };
  // Resolve conditional code roots and inline-table ownership together.  A
  // purely additive closure is order-dependent: adding a code root can make a
  // table owner reachable, which retroactively proves that root was table
  // bytes.  Keep the set of discovered active owners monotone, but recompute
  // reachability from durable roots after every owner growth.  A
  // self-bootstrapped cycle (table bytes make their own owner reachable) is
  // therefore rejected conservatively instead of oscillating or depending on
  // map key order.
  std::set<va_t> ActiveTableOwners;
  for (;;) {
    std::fill(Reachable.begin(), Reachable.end(), false);
    Worklist = std::queue<int>();
    auto RelocationRootSuppressed = [&](va_t Root) {
      if (DurableCFGRoots.count(Root))
        return false;
      auto Sources = RelocationCFGRootSources.find(Root);
      if (Sources == RelocationCFGRootSources.end() || Sources->second.empty())
        return false;
      return std::all_of(
          Sources->second.begin(), Sources->second.end(), [&](va_t Slot) {
            return std::any_of(
                ActiveTableOwners.begin(), ActiveTableOwners.end(),
                [&](va_t BranchAddr) {
                  auto Info = ResolvedTableInfo.find(BranchAddr);
                  return Info != ResolvedTableInfo.end() &&
                         std::binary_search(
                             Info->second.SuppressibleRelocationSlots.begin(),
                             Info->second.SuppressibleRelocationSlots.end(),
                             Slot);
                });
          });
    };
    for (va_t Root : PersistentCFGRoots) {
      if (RelocationRootSuppressed(Root))
        continue;
      auto It = AddrToBlock.find(Root);
      if (It == AddrToBlock.end() || Reachable[It->second])
        continue;
      Reachable[It->second] = true;
      Worklist.push(It->second);
    }
    Flood();

    for (bool Added = true; Added;) {
      Added = false;
      for (const auto &[Target, Sources] : DiscoveredCodeRefSources) {
        if (resolvedJumpTableOwnsStorageAddress(Target, &ActiveTableOwners)
                .value_or(false))
          continue;
        auto TargetBlock = AddrToBlock.find(Target);
        if (TargetBlock == AddrToBlock.end() || Reachable[TargetBlock->second])
          continue;
        const bool HasReachableSource =
            std::any_of(Sources.begin(), Sources.end(), IsReachableInsn);
        if (!HasReachableSource)
          continue;
        Reachable[TargetBlock->second] = true;
        Worklist.push(TargetBlock->second);
        Added = true;
      }
      Flood();
    }

    bool OwnerAdded = false;
    // Preserve the ordinary growth path. A published joint group needs an
    // all-members-or-none owner update, using its prepaid bounded copy.
    std::set<va_t> GroupOwners;
    if (GuardedGroupState && GuardedGroupState->Published)
      GroupOwners = ActiveTableOwners;
    auto &NextOwners = GuardedGroupState && GuardedGroupState->Published
                           ? GroupOwners
                           : ActiveTableOwners;
    for (const auto &[BranchAddr, Info] : ResolvedTableInfo) {
      (void)Info;
      auto Rec = Insns.find(BranchAddr);
      if (Rec == Insns.end() || Rec->second.JumpTableTargets.empty() ||
          !IsReachableInsn(BranchAddr))
        continue;
      OwnerAdded |= NextOwners.insert(BranchAddr).second;
    }
    if (GuardedGroupState && GuardedGroupState->Published) {
      closeGuardedGroupOwners(GroupOwners);
      OwnerAdded = GroupOwners != ActiveTableOwners;
      ActiveTableOwners = std::move(GroupOwners);
    }
    if (!OwnerAdded)
      break;
  }

  Func.Blocks.clear();
  return ActiveTableOwners;
}

void CFGBuilder::rebuildBlocks(LowFunc &Func) {
  Func.Blocks.clear();
  // Function temporaries belong to the normalized blocks, not to the decoded
  // instruction map from which this graph is rebuilt.
  Func.FunctionTemporaries.clear();
  Func.JumpTables.clear();
  Func.ValueDispatches.clear();

  auto ActiveTableOwners = provisionalTableOwners(Func);

  // Relative code relocations carry S+A-P in each physical slot.  During
  // speculative table recovery the relocation coordinate P+(S+A-P) can be
  // decoded as a provisional root even though the published table correctly
  // dispatches through its base.  If that coordinate lands inside a real
  // instruction, forming blocks before removing the stale root makes the real
  // case fall through into the overlapping decode stream and defeats the
  // block-level reachability view above.
  //
  // Build a final, instruction-level view instead.  Relocation evidence is
  // source-counted: a root is hidden only when every absolute or relative
  // source slot is owned by a reachable final table.  Persistent state remains
  // untouched so a later proof loss can restore the boundary.
  std::map<va_t, std::set<va_t>> FinalRelocationRootSources =
      RelocationCFGRootSources;
  prepareRelativeRelocationRootSourceCache();
  detail::mergeRelativeRelocationRootSources(RelativeRelocationRootSourceCache,
                                             BlockStarts,
                                             FinalRelocationRootSources);
  auto SuppressionRelocationRootSources = FinalRelocationRootSources;
  // Inline absolute tables do not seed discovery: their enclosing executable
  // range may belong to another function. Once their targets are decoded,
  // however, retain every source for final ownership arbitration. Otherwise a
  // table-only CodeRefTarget survives in downstream entry-state analysis even
  // though this CFG has consumed its exact slots. These extra sources only
  // qualify suppression; they must not seed otherwise unreachable table arms.
  if (CurrentImg && CurrentFuncRange) {
    std::map<va_t, std::set<va_t>> AbsoluteSources;
    absoluteRelocationRootIndex(*CurrentImg)
        .collectSources(*CurrentImg, CurrentFuncRange->first,
                        CurrentFuncRange->second, AbsoluteSources);
    for (const auto &[Target, Sources] : AbsoluteSources) {
      if (!Insns.count(Target))
        continue;
      for (va_t Slot : Sources)
        if (CurrentImg->hasExecutableCodeOwnerAt(Slot, ExecutableCodeOwners))
          SuppressionRelocationRootSources[Target].insert(Slot);
    }
    // An actual address operand is a separate source even when an inline
    // table also points at its target. Loader reclassification has removed
    // proved inline table fields from this operand inventory.
    for (const auto &[Slot, Field] : CurrentImg->CodeAddressRelocOperands) {
      const va_t Target = normalizeCodeAddress(Field.TargetVA, CurrentImg->Arch,
                                               CurrentImg->Mode);
      if (Insns.count(Target))
        SuppressionRelocationRootSources[Target].insert(Slot);
    }
  }

  struct EffectiveCFGView {
    std::set<va_t> ReachableInsns;
    std::set<va_t> AnalysisRoots;
    std::set<va_t> IndependentBoundaries;
    std::set<va_t> SuppressedRelocationRoots;
  };

  auto BuildEffectiveCFGView = [&](const std::set<va_t> &RequestedOwners) {
    std::set<va_t> GroupOwners;
    if (GuardedGroupState && GuardedGroupState->Published) {
      GroupOwners = RequestedOwners;
      closeGuardedGroupOwners(GroupOwners);
    }
    const auto &SuppressionOwners =
        GuardedGroupState && GuardedGroupState->Published ? GroupOwners
                                                          : RequestedOwners;
    EffectiveCFGView Result;
    std::set<va_t> OwnedRelocationSlots;
    for (va_t BranchAddr : SuppressionOwners) {
      auto InfoIt = ResolvedTableInfo.find(BranchAddr);
      if (InfoIt == ResolvedTableInfo.end())
        continue;
      const JumpTableInfo &Info = InfoIt->second;
      OwnedRelocationSlots.insert(Info.SuppressibleRelocationSlots.begin(),
                                  Info.SuppressibleRelocationSlots.end());
      const auto Branch = Insns.find(BranchAddr);
      if (!CurrentImg || !Info.IsRelative || !Info.HasBaseAddr ||
          Info.EntrySize != sizeof(uint32_t) || Branch == Insns.end() ||
          Branch->second.JumpTableTargets.empty())
        continue;
      const uint64_t Stride =
          Info.EntryStride != 0 ? Info.EntryStride : Info.EntrySize;
      if (Stride < Info.EntrySize)
        continue;
      auto AddExactSlot = [&](uint32_t I) {
        if (I != 0 && Stride > (InvalidVA - Info.BaseAddr) / I)
          return;
        const va_t Slot = Info.BaseAddr + uint64_t(I) * Stride;
        if (!CurrentImg->RelCodeRelocSlots.count(Slot) ||
            (ProtectedJumpTableRelocationSlots &&
             ProtectedJumpTableRelocationSlots->count(Slot)))
          return;
        OwnedRelocationSlots.insert(Slot);
      };
      if (!Info.EntryIndices.empty()) {
        if (Info.EntryIndices.size() != Branch->second.JumpTableTargets.size())
          continue;
        for (uint32_t I : Info.EntryIndices)
          AddExactSlot(I);
      } else if (!Info.RuntimeSlotIndices.empty()) {
        if (Info.RuntimeSlotIndices.size() !=
            Branch->second.JumpTableTargets.size())
          continue;
        for (uint32_t I : Info.RuntimeSlotIndices)
          AddExactSlot(I);
      } else {
        if (Branch->second.JumpTableTargets.size() >
            std::numeric_limits<uint32_t>::max())
          continue;
        for (size_t I = 0; I < Branch->second.JumpTableTargets.size(); ++I)
          AddExactSlot(static_cast<uint32_t>(I));
      }
    }

    for (const auto &[Root, Sources] : SuppressionRelocationRootSources) {
      if (DurableCFGRoots.count(Root) || Sources.empty())
        continue;
      if (std::all_of(Sources.begin(), Sources.end(), [&](va_t Slot) {
            return OwnedRelocationSlots.count(Slot) != 0;
          }))
        Result.SuppressedRelocationRoots.insert(Root);
    }

    // The decoded map is immutable throughout this walk. Keep its iterator
    // until the instruction is visited, including for non-linear streams.
    using InsnIt = decltype(Insns.cbegin());
    std::queue<InsnIt> InsnWorklist;
    auto QueueInsn = [&](InsnIt It) {
      if (It == Insns.end() || !Result.ReachableInsns.insert(It->first).second)
        return false;
      InsnWorklist.push(It);
      return true;
    };
    // Only suppressed starts need evidence of another boundary. They
    // cannot enter the graph as independent roots here.
    auto QueueIndependentRoot = [&](va_t Root) {
      if (Result.SuppressedRelocationRoots.count(Root))
        return;
      if (QueueInsn(Insns.find(Root)))
        Result.AnalysisRoots.insert(Root);
    };
    for (va_t Root : PersistentCFGRoots)
      QueueIndependentRoot(Root);
    for (const auto &[Root, Sources] : FinalRelocationRootSources) {
      (void)Sources;
      QueueIndependentRoot(Root);
    }

    auto QueueControlTarget = [&](va_t Target) {
      if (Target == InvalidVA)
        return;
      if (Result.SuppressedRelocationRoots.count(Target))
        Result.IndependentBoundaries.insert(Target);
      QueueInsn(Insns.find(Target));
    };
    auto FloodInstructions = [&] {
      while (!InsnWorklist.empty()) {
        const InsnIt It = InsnWorklist.front();
        InsnWorklist.pop();
        const InsnRecord &Rec = It->second;
        if (Rec.IsRet && Rec.IsCond && Rec.IsBranch) {
          QueueControlTarget(Rec.BranchTarget);
        } else if (Rec.IsRet) {
          continue;
        } else if (Rec.IsBranch && Rec.IsIndirect) {
          if (Rec.IsCond)
            QueueControlTarget(
                runtimeFallthrough(CurrentImg, Rec.Addr + Rec.Size));
          for (va_t Target : Rec.JumpTableTargets)
            QueueControlTarget(Target);
        } else if (Rec.IsBranch && !Rec.IsIndirect && !Rec.IsCall) {
          if (Rec.IsCond)
            QueueControlTarget(
                runtimeFallthrough(CurrentImg, Rec.Addr + Rec.Size));
          QueueControlTarget(Rec.BranchTarget);
        } else if (!Rec.IsBranch || Rec.IsCall) {
          if (!Rec.IsNoReturnCall || Rec.IsCond) {
            const va_t Next =
                runtimeFallthrough(CurrentImg, Rec.Addr + Rec.Size);
            // A replacement, an overlapping stream or a gap can make the
            // next record in address order a different instruction.
            const auto Following = std::next(It);
            QueueInsn(Following != Insns.end() && Following->first == Next
                          ? Following
                          : Insns.find(Next));
          }
        }
      }
    };
    FloodInstructions();

    for (bool Added = true; Added;) {
      Added = false;
      for (const auto &[Target, Sources] : DiscoveredCodeRefSources) {
        if (resolvedJumpTableOwnsStorageAddress(Target, &SuppressionOwners)
                .value_or(false))
          continue;
        const bool HasReachableSource =
            std::any_of(Sources.begin(), Sources.end(), [&](va_t Source) {
              return Result.ReachableInsns.count(Source) != 0;
            });
        if (!HasReachableSource)
          continue;
        const auto It = Insns.find(Target);
        if (It == Insns.end())
          continue;
        Result.AnalysisRoots.insert(Target);
        if (Result.SuppressedRelocationRoots.count(Target))
          Result.IndependentBoundaries.insert(Target);
        Added |= QueueInsn(It);
      }
      FloodInstructions();
    }
    return Result;
  };

  // Suppression authority is decreasing: once filtering proves that an owner
  // was reachable only through the overlap stream it tried to hide, revoke
  // that owner and restore its roots.  The shared helper bounds adversarial
  // owner chains and rebuilds with no suppression on exhaustion.
  EffectiveCFGView FinalView;
  const std::set<va_t> FinalSuppressionOwners =
      detail::refineRelocationRootSuppressionOwners(
          std::move(ActiveTableOwners), [&](const std::set<va_t> &Owners) {
            FinalView = BuildEffectiveCFGView(Owners);
            std::set<va_t> ReachableOwners;
            for (va_t BranchAddr : Owners) {
              const auto Rec = Insns.find(BranchAddr);
              if (Rec != Insns.end() && !Rec->second.JumpTableTargets.empty() &&
                  FinalView.ReachableInsns.count(BranchAddr))
                ReachableOwners.insert(BranchAddr);
            }
            // Only a subsequent rebuild of a genuinely published complete
            // group may inject member loss. Normal owner closure performs the
            // transitive withdrawal; the hook removes just one owner.
            if (RevokePublishedJumpTableGroupOwnerForTesting &&
                !JumpTableGroupLifecycleForTesting.OwnerRevocationInjected &&
                JumpTableGroupLifecycleForTesting.PublishedMemberCount != 0 &&
                guardedGroupIsComplete()) {
              const auto &Key = GuardedGroupState->Key;
              bool AllPresent = true;
              for (size_t I = 0; I < Key.MemberCount; ++I)
                AllPresent &= ReachableOwners.count(Key.Members[I]) != 0;
              if (AllPresent) {
                JumpTableGroupLifecycleForTesting.OwnerRevocationInjected =
                    true;
                JumpTableGroupLifecycleForTesting.OwnerCountBeforeRevocation =
                    Key.MemberCount;
                ReachableOwners.erase(Key.Members[0]);
              }
            }
            closeGuardedGroupOwners(ReachableOwners);
            return ReachableOwners;
          });
  if (GuardedGroupState && GuardedGroupState->Published) {
    const auto &Key = GuardedGroupState->Key;
    bool Complete = guardedGroupIsComplete();
    for (size_t I = 0; I < Key.MemberCount; ++I)
      Complete &= FinalSuppressionOwners.count(Key.Members[I]) != 0;
    if (!Complete) {
      withdrawGuardedJumpTableGroup(/*Reject=*/true);
      if (JumpTableGroupLifecycleForTesting.OwnerRevocationInjected)
        JumpTableGroupLifecycleForTesting.OwnerRevocationClearedAllMembers =
            guardedGroupHasNoLiveMembers();
      rebuildBlocks(Func);
      return;
    }
  }

  // Relative relocation roots are deliberately absent from OrdinaryCFGRoots
  // during selector proof: a protected/excluded physical slot must not
  // bootstrap its table domain.  Grant the ordinary address-taken role only
  // in this final immutable view, after suppression is settled and the exact
  // root is known to be decoded and independently published.
  std::set<va_t> FinalOrdinaryAnalysisRoots = OrdinaryCFGRoots;
  for (const auto &[Root, Sources] : FinalRelocationRootSources)
    if (!Sources.empty() && !FinalView.SuppressedRelocationRoots.count(Root) &&
        FinalView.AnalysisRoots.count(Root) && Insns.count(Root))
      FinalOrdinaryAnalysisRoots.insert(Root);

  std::vector<va_t> EffectiveStarts;
  EffectiveStarts.reserve(BlockStarts.size());
  for (va_t Start : BlockStarts) {
    if (Start != Func.Entry && !FinalView.ReachableInsns.count(Start))
      continue;
    if (Start != Func.Entry && !Insns.count(Start))
      continue;
    if (FinalView.SuppressedRelocationRoots.count(Start) &&
        !FinalView.IndependentBoundaries.count(Start))
      continue;
    EffectiveStarts.push_back(Start);
  }
  Func.Blocks.reserve(EffectiveStarts.size());
  std::map<va_t, int> EffectiveAddrToBlock;
  // Merge the ordered reachable addresses with the decoded records
  // once. Retain each block's records just long enough to allocate its
  // operations and boundaries at their final sizes.
  auto Record = Insns.cbegin();
  auto Next = FinalView.ReachableInsns.cbegin();
  llvm::SmallVector<decltype(Record), 16> Kept;
  for (size_t I = 0; I < EffectiveStarts.size(); ++I) {
    LowBlock Block;
    Block.Id = static_cast<int>(I);
    Block.StartAddr = EffectiveStarts[I];
    const va_t End =
        I + 1 < EffectiveStarts.size() ? EffectiveStarts[I + 1] : InvalidVA;
    Kept.clear();
    size_t OpCount = 0;
    for (; Next != FinalView.ReachableInsns.end() && *Next < End; ++Next) {
      if (*Next < Block.StartAddr)
        continue;
      while (Record != Insns.end() && Record->first < *Next)
        ++Record;
      if (Record == Insns.end() || Record->first != *Next)
        continue;
      Kept.push_back(Record);
      OpCount += Record->second.Ops.size();
    }
    Block.Ops.reserve(OpCount);
    Block.InstructionBoundaries.reserve(Kept.size());
    for (auto It : Kept) {
      const uint64_t FirstOp = static_cast<uint64_t>(Block.Ops.size());
      Block.Ops.insert(Block.Ops.end(), It->second.Ops.begin(),
                       It->second.Ops.end());
      Block.InstructionBoundaries.push_back(
          makeInstructionBoundary(It->second, FirstOp));
      Block.EndAddr = It->first + It->second.Size;
    }
    EffectiveAddrToBlock.emplace_hint(EffectiveAddrToBlock.end(),
                                      Block.StartAddr, Block.Id);
    Func.Blocks.push_back(std::move(Block));
  }
  linkSuccessors(Func, EffectiveAddrToBlock);
  PublishedBlockStarts = std::move(EffectiveStarts);

  normalizeEntryBlock(Func);
  PublishedReachableInsns = std::move(FinalView.ReachableInsns);
  Func.ModuleAnalysisRoots.clear();
  for (va_t Root : FinalView.AnalysisRoots)
    if (PublishedReachableInsns.count(Root))
      Func.ModuleAnalysisRoots.insert(Root);

  // Publish the positive ordinary-entry role independently from the complete
  // root inventory.  A disconnected address-taken root inherits that role
  // only when an ordinary-reachable instruction actually takes its address;
  // an exception-only handler cannot bootstrap another handler's RETURN into
  // ordinary returned-value evidence.
  Func.OrdinaryModuleAnalysisRoots.clear();
  std::vector<bool> OrdinaryReachable(Func.Blocks.size(), false);
  std::queue<int> OrdinaryWorklist;
  auto QueueOrdinaryRoot = [&](va_t Root) {
    LowBlock *Block = Func.blockFor(Root);
    if (!Block)
      return false;
    Func.OrdinaryModuleAnalysisRoots.insert(Root);
    if (!OrdinaryReachable[Block->Id]) {
      OrdinaryReachable[Block->Id] = true;
      OrdinaryWorklist.push(Block->Id);
    }
    return true;
  };
  auto FloodOrdinary = [&]() {
    while (!OrdinaryWorklist.empty()) {
      const int BlockId = OrdinaryWorklist.front();
      OrdinaryWorklist.pop();
      for (int Succ : Func.Blocks[BlockId].Succs)
        if (Succ >= 0 && Succ < static_cast<int>(Func.Blocks.size()) &&
            !OrdinaryReachable[Succ]) {
          OrdinaryReachable[Succ] = true;
          OrdinaryWorklist.push(Succ);
        }
    }
  };
  for (va_t Root : Func.ModuleAnalysisRoots)
    if (FinalOrdinaryAnalysisRoots.count(Root))
      QueueOrdinaryRoot(Root);
  FloodOrdinary();
  for (bool Added = true; Added;) {
    Added = false;
    for (const auto &[Target, Sources] : DiscoveredCodeRefSources) {
      if (!Func.ModuleAnalysisRoots.count(Target) ||
          Func.OrdinaryModuleAnalysisRoots.count(Target))
        continue;
      const bool HasOrdinarySource =
          std::any_of(Sources.begin(), Sources.end(), [&](va_t Source) {
            LowBlock *SourceBlock = Func.blockFor(Source);
            return SourceBlock && OrdinaryReachable[SourceBlock->Id];
          });
      if (!HasOrdinarySource)
        continue;
      Added |= QueueOrdinaryRoot(Target);
    }
    FloodOrdinary();
  }
  linkExceptionalSuccessors(Func);
  extractJumpTables(Func);
  resolveAArch64PAuthPrefixes(Func);
  resolveX86BoundedLeaves(Func);
  fixupFpuStack(Func, FinalView.SuppressedRelocationRoots);
  if (Func.AnalysisOnly && Func.ExceptionMetadata &&
      Func.ExceptionMetadata->Registration)
    x86_registration::prepareRegistrationDisplayFrame(Func, CurrentImg);
}

//===----------------------------------------------------------------------===//
// fixupFpuStack — the x86/x86-64 x87 stack-pointer (TOP) fixup — is
// architecture-gated, so it is defined in CFGBuilderX86Fpu.cpp following the
// target-dispatch split used by the jump-table detectors.
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// linkSuccessors — wire up block successor/predecessor edges
//===----------------------------------------------------------------------===//

void CFGBuilder::linkSuccessors(LowFunc &Func,
                                const std::map<va_t, int> &AddrToBlock) {
  for (size_t I = 0; I < Func.Blocks.size(); ++I) {
    auto &Blk = Func.Blocks[I];
    if (Blk.Ops.empty() && Blk.InstructionBoundaries.empty())
      continue;

    va_t LastAddr = !Blk.InstructionBoundaries.empty()
                        ? Blk.InstructionBoundaries.back().Address
                        : Blk.Ops.back().Addr;
    auto It = Insns.find(LastAddr);
    if (It == Insns.end())
      continue;
    auto &Rec = It->second;

    if (Rec.IsRet && Rec.IsCond && Rec.IsBranch) {
      auto BIt = AddrToBlock.find(Rec.BranchTarget);
      if (Rec.BranchTarget != InvalidVA && BIt != AddrToBlock.end())
        Blk.Succs.push_back(BIt->second);
    } else if (Rec.IsRet) {
      // Terminal — no successors.
    } else if (Rec.IsBranch && Rec.IsIndirect) {
      if (Rec.IsCond) {
        const va_t Fall = runtimeFallthrough(CurrentImg, Rec.Addr + Rec.Size);
        auto FIt = AddrToBlock.find(Fall);
        if (FIt != AddrToBlock.end())
          Blk.Succs.push_back(FIt->second);
      }
      for (va_t T : Rec.JumpTableTargets) {
        auto TIt = AddrToBlock.find(T);
        if (TIt != AddrToBlock.end())
          Blk.Succs.push_back(TIt->second);
      }
    } else if (Rec.IsBranch && !Rec.IsIndirect && !Rec.IsCall) {
      if (Rec.IsCond) {
        va_t Fall = runtimeFallthrough(CurrentImg, Rec.Addr + Rec.Size);
        auto FIt = AddrToBlock.find(Fall);
        if (FIt != AddrToBlock.end())
          Blk.Succs.push_back(FIt->second);
      }
      auto BIt = AddrToBlock.find(Rec.BranchTarget);
      if (Rec.BranchTarget != InvalidVA && BIt != AddrToBlock.end())
        Blk.Succs.push_back(BIt->second);
    } else if (!Rec.IsBranch || Rec.IsCall) {
      // An unconditional no-return call ends control flow.  A conditional
      // call still reaches the next block when its predicate is false.
      const auto Fall =
          AddrToBlock.find(runtimeFallthrough(CurrentImg, Rec.Addr + Rec.Size));
      if ((!Rec.IsNoReturnCall || Rec.IsCond) && Fall != AddrToBlock.end())
        Blk.Succs.push_back(Fall->second);
    }

    // A predicated non-control ARM instruction uses an instruction-local
    // `COND_BR next, !predicate`: its encoded target and architectural
    // fallthrough are intentionally the same block.  Keep one logical CFG
    // edge while the flattened LowOps retain both micro-CFG paths.  Stable
    // deduplication also prevents duplicate jump-table destinations from
    // manufacturing duplicate phi inputs.
    size_t Count = 0;
    for (int Succ : Blk.Succs)
      if (!llvm::is_contained(llvm::ArrayRef(Blk.Succs).take_front(Count),
                              Succ))
        Blk.Succs[Count++] = Succ;
    Blk.Succs.resize(Count);

    for (int S : Blk.Succs) {
      if (S >= 0 && S < static_cast<int>(Func.Blocks.size()))
        Func.Blocks[S].Preds.push_back(Blk.Id);
    }
  }
}

// Exceptional successor/predecessor linking is defined in
// CFGBuilderException.cpp.

} // namespace neverd
