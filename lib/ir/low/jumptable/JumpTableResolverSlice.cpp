//===- JumpTableResolverSlice.cpp - Backward data-flow slicing ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Backward data-flow slicing over an instruction's micro-ops: reaching-
/// definition lookup, copy/extend chain tracing to a source register, scaled
/// index recovery, table load-address decomposition, and frame-slot keying.
/// Also hosts the two single-record base detectors that are built directly on
/// this slicing — the generic absolute-table slice and the PIC-relative table.
///
/// Part of the CFGBuilder jump-table resolver; see JumpTableResolver.cpp for
/// top-level strategy dispatch and JumpTableResolverDetail.h for the shared
/// declarations of the helpers defined here.
///
//===----------------------------------------------------------------------===//

#include "AffineFrameState.h"
#include "JumpTableResolverDetail.h"
#include "ResolverBlockMemo.h"
#include "ResolverDefinitionCache.h"
#include "ResolverExactDefinitions.h"
#include "ResolverFiniteState.h"
#include "ResolverLaneView.h"
#include "ResolverMemoryDefinitionCache.h"
#include "ResolverPendingWalks.h"
#include "ResolverPointLookup.h"
#include "ResolverValueSources.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxFault.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/AArch64ImmediateMemoryImage.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportedMemoryCopy.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/ir/low/RegistrationSharedCall.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/solver/BitVectorSolver.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/DivisionByConstantInfo.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <charconv>
#include <climits>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace neverd {

bool detail::recordUniqueJumpTableProofPoint(
    std::map<JumpTableProofPoint, JumpTableProofLocation> &UniquePoints,
    std::set<JumpTableProofPoint> &AmbiguousPoints, JumpTableProofPoint Point,
    JumpTableProofLocation Location) {
  if (AmbiguousPoints.count(Point))
    return false;
  auto [It, Inserted] = UniquePoints.try_emplace(Point, Location);
  if (Inserted)
    return true;
  UniquePoints.erase(It);
  AmbiguousPoints.insert(Point);
  return false;
}

namespace {

/// The alignment `and sp, -Alignment` applies: a scalar mask whose value at
/// the operation's width is minus a power of two.
std::optional<uint64_t> stackAlignment(const NdVar &Mask, uint16_t Width) {
  const std::optional<int64_t> Value = stackSignedDelta(Mask, Width);
  if (!Value || *Value >= -1 || *Value == std::numeric_limits<int64_t>::min())
    return std::nullopt;
  const uint64_t Alignment = static_cast<uint64_t>(-*Value);
  if (!std::has_single_bit(Alignment) ||
      Alignment > detail::AffineFrameState::MaxAlignment)
    return std::nullopt;
  return Alignment;
}

size_t orderedSetLookupWork(size_t Count) {
  // The evidence charge is 1 + ceil(log2(Count)), including one unit for an
  // empty lookup. Compute it without walking the tree height for every debit.
  return Count > 1 ? 1 + std::bit_width(Count - 1) : 1;
}

// Instructions and most proof points arrive in address order. Preserve the
// ordinary lower_bound result for duplicate or out-of-order points, while
// avoiding a full tree search for the usual append or repeated-last-key case.
template <typename Key, typename Value, typename Allocator>
auto ascendingLowerBound(
    std::map<Key, Value, std::less<Key>, Allocator> &Values, const Key &K) {
  if (Values.empty())
    return Values.end();
  const auto Last = std::prev(Values.end());
  if (Last->first < K)
    return Values.end();
  if (Last->first == K)
    return Last;
  return Values.lower_bound(K);
}

using detail::ResolverBlockMemo;

/// Whether Op is a well-formed intrinsic that only checks a condition and
/// faults where it fails (onlyChecksForAFault): the alignment check of a
/// `movaps`, a division's precondition.  Such an operation writes no register
/// and no memory, so a value or a frame cell that reaches it also leaves it.
bool intrinsicOnlyChecksForAFault(const LowOp &Op) {
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs >= 1 &&
         Op.Inputs[0].isConst() && Op.Inputs[0].Size == sizeof(Intrinsic) &&
         Op.Inputs[0].Offset < static_cast<uint64_t>(Intrinsic::_Count) &&
         Op.Output.Size == 0 &&
         onlyChecksForAFault(static_cast<Intrinsic>(Op.Inputs[0].Offset));
}

// These ordered accesses have one explicit address. A kernel faulting
// exclusive store also returns a (status, fault) pair, hence LinuxFaultLoad.
// This is an address proof only: no write is assumed to have succeeded.
const NdVar *orderedAArch64Address(const LowOp &Op) {
  if (Op.Opcode == NdOp::LOAD &&
      Op.MemoryOrdering == NdMemoryOrdering::Acquire &&
      Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
      Op.NumInputs == 1 && Op.Output.Size &&
      Op.Inputs[0].Size == kAddressMemoryPointerBytes)
    return &Op.Inputs[0];
  if (Op.Opcode == NdOp::ATOMIC_ADD && Op.NumInputs == 2 &&
      Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
    const auto Memory = lowMemoryOperands(Op);
    if (Memory.Complete && Memory.Address->Size == kAddressMemoryPointerBytes)
      return Memory.Address;
  }
  if (const auto Memory = lowIntrinsicMemoryOperands(Op);
      Memory.Complete && Memory.Address->Size == kAddressMemoryPointerBytes)
    return Memory.Address;
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs < 4 ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(Intrinsic) ||
      Op.Inputs[0].Offset !=
          static_cast<uint64_t>(Intrinsic::A64_LinuxFaultLoad) ||
      !Op.Output.isTemp() || Op.Output.Size != 16 || !Op.Inputs[1].isConst() ||
      Op.Inputs[1].Size != 4 || !Op.Inputs[2].isConst() ||
      Op.Inputs[2].Size != 2 || !Op.Inputs[3].isReg() ||
      Op.Inputs[3].Size != 8 ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return nullptr;
  const auto Access =
      aarch64_linux::Access::get(Op.Inputs[1].Offset, Op.Inputs[2].Offset);
  if (!Access)
    return nullptr;
  if (Access->Op.Action == aarch64_linux::Effect::LoadExclusive)
    return Op.NumInputs == 4 && Op.MemoryOrdering == NdMemoryOrdering::Relaxed
               ? &Op.Inputs[3]
               : nullptr;
  if (Access->Op.Action == aarch64_linux::Effect::StoreExclusive &&
      Op.NumInputs == 5 && Op.Inputs[4].isReg() && Op.Inputs[4].Size == 8 &&
      (Op.MemoryOrdering == NdMemoryOrdering::Release ||
       Op.MemoryOrdering == NdMemoryOrdering::Relaxed))
    return &Op.Inputs[3];
  return nullptr;
}

bool intrinsicMayClobberFrameMemory(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || lowAArch64AddressLoadShapeIsValid(Op))
    return false;
  if (Op.NumInputs < 1 || !Op.Inputs[0].isConst())
    return true;
  // A check that only faults stores nothing: the frame is as it was on every
  // path that goes on past it.
  if (intrinsicOnlyChecksForAFault(Op))
    return false;
  const Intrinsic Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  switch (Id) {
  // Ordering/cache hints and trap-only preconditions do not change the stored
  // scalar value.  Everything else marked side-effecting is conservatively a
  // memory barrier here:
  // system calls and architecture memory intrinsics lack a LowIR summary that
  // could prove an escaped frame slot unchanged.
  case Intrinsic::Dmb:
  case Intrinsic::Dsb:
  case Intrinsic::Isb:
  case Intrinsic::ArmDmb:
  case Intrinsic::ArmDsb:
  case Intrinsic::ArmIsb:
  case Intrinsic::Mfence:
  case Intrinsic::Lfence:
  case Intrinsic::Sfence:
  case Intrinsic::Prefetch:
  case Intrinsic::Pause:
  case Intrinsic::X86RequireDivPrecondition:
    return false;
  default:
    return isSideeffectIntrinsic(Id);
  }
}

// Required shapes for scalar records retained by the resolver. Unknown
// opcodes acquire no shape or numerical semantics from this table.
static std::optional<unsigned> resolverExplicitInputCount(NdOp Opcode) {
  unsigned Required = 0;
  switch (Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::INT_NEGATE:
  case NdOp::INT_NOT:
  case NdOp::BOOL_NOT:
  case NdOp::INT_NEG2:
  case NdOp::POPCOUNT:
  case NdOp::LZCOUNT:
  case NdOp::CAST:
    Required = 1;
    break;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_MULT:
  case NdOp::INT_DIV:
  case NdOp::INT_SDIV:
  case NdOp::INT_REM:
  case NdOp::INT_SREM:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::CONCAT:
  case NdOp::SUBBYTES:
    Required = 2;
    break;
  case NdOp::SELECT:
  case NdOp::EXTRACT:
    Required = 3;
    break;
  case NdOp::INSERT:
    Required = 4;
    break;
  default:
    return std::nullopt;
  }
  return Required;
}

static bool resolverHasCompleteExplicitInputs(const LowOp &Op) {
  const std::optional<unsigned> Required =
      resolverExplicitInputCount(Op.Opcode);
  if (!Required || Op.Output.Size == 0 || Op.NumInputs > std::size(Op.Inputs) ||
      Op.NumInputs != *Required)
    return false;
  for (unsigned I = 0; I < *Required; ++I)
    if (Op.Inputs[I].Size == 0 ||
        (!Op.Inputs[I].isReg() && !Op.Inputs[I].isTemp() &&
         !Op.Inputs[I].isConst()))
      return false;
  return true;
}

/// Architecture-neutral snapshot of the instruction facts needed by the
/// jump-table provenance proof.  Keeping this separate from CFGBuilder's
/// private InsnRecord lets the graph/data-flow implementation stay local to
/// this translation unit without exposing another public CFG type.
/// The owning instruction map and selected target vectors remain unchanged
/// until the enclosing synchronous query returns. The graph copies the
/// operations it retains; the snapshot only borrows its two payloads.
struct ResolverInsnSnapshot {
  va_t Addr = 0;
  uint16_t Size = 0;
  llvm::ArrayRef<LowOp> Ops;
  bool IsBranch = false;
  bool IsCond = false;
  bool IsCall = false;
  bool IsRet = false;
  bool IsIndirect = false;
  bool IsOpaqueTerminator = false;
  bool IsResumableTerminator = false;
  bool IsNoReturnCall = false;
  bool IsInstructionGuard = false;
  va_t BranchTarget = InvalidVA;
  llvm::ArrayRef<va_t> JumpTableTargets;
};

struct ResolverConditionEdges {
  const LowOp *Condition = nullptr;
  va_t TrueTarget = InvalidVA;
  va_t FalseTarget = InvalidVA;
  bool GuardedTerminalEffect = false;
};

// Callers prepay one complete instruction-op traversal. ARM represents a
// conditional branch as COND_BR next,!cond; BRANCH target. Its false edge is
// the explicit transfer, not the next instruction used by the true edge.
static std::optional<ResolverConditionEdges>
resolverConditionEdges(const ResolverInsnSnapshot &Insn) {
  if (Insn.Size > InvalidVA - Insn.Addr)
    return std::nullopt;
  ResolverConditionEdges Edges;
  Edges.FalseTarget = Insn.Addr + Insn.Size;
  for (const LowOp &Op : Insn.Ops) {
    if (Op.Addr != Insn.Addr)
      continue;
    if (Op.Opcode == NdOp::COND_BR) {
      if (Edges.Condition || Op.NumInputs < 2 || !Op.Inputs[0].isConst())
        return std::nullopt;
      Edges.Condition = &Op;
      Edges.TrueTarget = Op.Inputs[0].Offset;
    } else if (Edges.Condition && Op.Opcode == NdOp::BRANCH) {
      if (Op.NumInputs < 1 || !Op.Inputs[0].isConst())
        return std::nullopt;
      Edges.FalseTarget = Op.Inputs[0].Offset;
      break;
    } else if (Edges.Condition && Insn.IsInstructionGuard &&
               (Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::INDIR_BR)) {
      Edges.GuardedTerminalEffect = true;
    }
  }
  return Edges.Condition ? std::optional<ResolverConditionEdges>(Edges)
                         : std::nullopt;
}

// Unconstrained serves queries that compare reaching values structurally. Only
// the finite-domain solver interprets an edge constraint; for a structural
// match, a constraint wrapper could only make an arm differ from the value it
// constrains. Leaving the constraint out over-approximates the feasible values.
enum class ResolverPredicateMode : uint8_t {
  Equality,
  Unsigned,
  Joined,
  Unconstrained
};

// The last instruction determines one condition and one local producer search.
// Its applicability depends on the predicate mode and register views, never
// on which successor or value reached the edge. A negative position means
// no predicate walk is needed; a nonnegative one still needs a fresh walk.
struct ResolverPredicateDemand {
  const TargetRegInfo *Registers = nullptr;
  size_t Work = 0;
  int Before = -1;
  ResolverPredicateMode Mode = ResolverPredicateMode::Equality;
};

struct ResolverFlowBlock {
  va_t Start = 0;
  std::vector<LowOp> Ops;
  std::vector<int> Preds;
  std::vector<int> Succs;
  unsigned ExternalSuccs = 0;
  bool HasCall = false;
  bool HasOpaqueTerminator = false;
  bool HasResumableTerminator = false;
  const ResolverInsnSnapshot *LastInsn = nullptr;
  mutable ResolverPredicateDemand PredicateDemand;
};

// Most graphs emit strictly increasing (address, sequence) pairs. Keep that
// stream contiguous. The first exception moves its prefix to the ordinary
// tree once, so disordered input never needs repeated linear insertions.
class ResolverProofPoints {
  using Point = detail::JumpTableProofPoint;
  using Location = detail::JumpTableProofLocation;
  using Record = std::pair<Point, Location>;
  std::vector<Record> Ordered;
  std::pmr::map<Point, Location> Tree;
  bool UsingTree = false;

public:
  explicit ResolverProofPoints(std::pmr::memory_resource *Storage)
      : Tree(Storage) {}
  size_t size() const { return UsingTree ? Tree.size() : Ordered.size(); }

  // A second occurrence retires the unique mapping. The caller owns the
  // ambiguous set, including any further occurrences, and all work charges.
  template <typename Charge>
  bool record(Point Key, Location Value, Charge &&ChargeNew, bool &Duplicate) {
    Duplicate = false;
    if (!UsingTree) {
      if (Ordered.empty() || Ordered.back().first < Key) {
        if (!ChargeNew())
          return false;
        Ordered.emplace_back(Key, Value);
        return true;
      }
      for (const auto &R : Ordered)
        Tree.emplace_hint(Tree.end(), R);
      std::vector<Record>().swap(Ordered);
      UsingTree = true;
    }
    auto It = ascendingLowerBound(Tree, Key);
    if (It != Tree.end() && It->first == Key) {
      Tree.erase(It);
      Duplicate = true;
      return true;
    }
    if (!ChargeNew())
      return false;
    Tree.emplace_hint(It, Key, Value);
    return true;
  }

  void remap(llvm::ArrayRef<int> OldToNew) {
    auto keep = [&](Location &L) {
      int &Old = L.first;
      if (Old < 0 || Old >= static_cast<int>(OldToNew.size()) ||
          OldToNew[Old] < 0)
        return false;
      Old = OldToNew[Old];
      return true;
    };
    if (UsingTree) {
      for (auto It = Tree.begin(); It != Tree.end();)
        if (keep(It->second))
          ++It;
        else
          It = Tree.erase(It);
      return;
    }
    auto Out = Ordered.begin();
    for (auto It = Ordered.begin(); It != Ordered.end(); ++It)
      if (keep(It->second)) {
        if (Out != It)
          *Out = *It;
        ++Out;
      }
    Ordered.erase(Out, Ordered.end());
  }

  std::optional<Location> lookup(Point Key,
                                 detail::ResolverPointLookup &Points) const {
    if (UsingTree)
      return Points.find(Tree, Key);
    auto It =
        std::lower_bound(Ordered.begin(), Ordered.end(), Key,
                         [](const Record &R, Point P) { return R.first < P; });
    if (It == Ordered.end() || It->first != Key)
      return std::nullopt;
    return It->second;
  }
};

struct ResolverFlowGraph {
  // Ordered proof indexes are built and retired together. Keep their nodes
  // in one query-owned arena instead of allocating/freeing every tree node.
  // The stable heap address survives returning the graph by value, and this
  // first member is destroyed after every container that refers to it.
  std::unique_ptr<std::pmr::monotonic_buffer_resource> IndexStorage =
      std::make_unique<std::pmr::monotonic_buffer_resource>(
          std::pmr::new_delete_resource());
  std::vector<ResolverFlowBlock> Blocks;
  std::pmr::map<va_t, int> InsnToBlock{IndexStorage.get()};
  ResolverProofPoints PointToOp{IndexStorage.get()};
  std::pmr::set<detail::JumpTableProofPoint> AmbiguousPoints{
      IndexStorage.get()};
  std::set<va_t> InstructionGuards;
  /// Durable and conditional block-entry roots that actually seeded the final
  /// pruned graph.  Dominance and live-in identity must use this set rather
  /// than graph indegree or PersistentCFGRoots alone.
  std::vector<int> RootBlocks;
  mutable detail::ResolverDefinitionCache Definitions;
  mutable detail::ResolverMemoryDefinitionCache MemoryDefinitions;
  mutable detail::ResolverPointLookup Points;

  std::optional<detail::JumpTableProofLocation>
  findPoint(detail::JumpTableProofPoint Point) const {
    return PointToOp.lookup(Point, Points);
  }

  ResolverFlowGraph() = default;
  ResolverFlowGraph(ResolverFlowGraph &&) = default;
  // Moving the arena over a populated graph would release storage before its
  // old indexes are retired. Graphs are only constructed and returned.
  ResolverFlowGraph &operator=(ResolverFlowGraph &&) = delete;
};

// A direct call to the following instruction is an internal CFG edge. On
// i386 it also pushes the PC for a following POP, whose value is checked by
// the separate exact GOTPC model. It must not be confused with a call into an
// unmodeled callee when checking that a candidate proof graph is closed.
static bool isExactLocalCallNext(const ResolverInsnSnapshot &Insn) {
  if (!Insn.IsCall || Insn.IsIndirect || Insn.IsBranch || Insn.IsRet ||
      Insn.IsNoReturnCall || Insn.Size == 0 ||
      Insn.Addr > InvalidVA - Insn.Size)
    return false;
  const va_t Next = Insn.Addr + Insn.Size;
  unsigned Calls = 0;
  for (const LowOp &Op : Insn.Ops) {
    if (Op.Opcode == NdOp::INDIR_CALL)
      return false;
    if (Op.Opcode != NdOp::CALL)
      continue;
    if (++Calls != 1 || Op.NumInputs < 1 || !Op.Inputs[0].isConst() ||
        Op.Inputs[0].Offset != Next)
      return false;
  }
  return Calls == 1;
}

/// Consume one candidate-local graph-construction allowance.  A null budget
/// keeps the established non-fixed-point callers unmetered; fixed-point callers
/// pass the same balance through snapshotting, graph construction, and value
/// resolution so no nested graph can receive a fresh allowance.
static bool consumeResolverGraphWork(size_t *Budget, size_t Amount = 1) {
  if (!Budget)
    return true;
  if (Amount > *Budget) {
    *Budget = 0;
    return false;
  }
  *Budget -= Amount;
  return true;
}

template <typename InsnMap, typename TargetSelector, typename Consume>
static bool copyResolverInsnSnapshots(
    const InsnMap &Insns, std::vector<ResolverInsnSnapshot> &Snapshot,
    TargetSelector &&SelectTargets, Consume &&ConsumeWork) {
  auto consumeProduct = [&](size_t Count, size_t Cost) {
    if (Count != 0 && Cost > std::numeric_limits<size_t>::max() / Count) {
      ConsumeWork(std::numeric_limits<size_t>::max());
      return false;
    }
    return ConsumeWork(Count * Cost);
  };

  // Preserve the established accounting for snapshot and payload lifetimes.
  // Borrowing avoids materializing the two payload copies, but does not change
  // exhaustion boundaries or give nested proof work an extra allowance.
  if (!consumeProduct(Insns.size(), 2) || !ConsumeWork(2))
    return false;
  Snapshot.reserve(Insns.size());
  for (const auto &[Addr, Rec] : Insns) {
    const std::vector<va_t> &Targets = SelectTargets(Addr, Rec);
    if (!ConsumeWork(6) || !consumeProduct(Rec.Ops.size(), 3) ||
        !consumeProduct(Targets.size(), 3))
      return false;
    ResolverInsnSnapshot S;
    S.Addr = Addr;
    S.Size = Rec.Size;
    S.Ops = Rec.Ops;
    S.IsBranch = Rec.IsBranch;
    S.IsCond = Rec.IsCond;
    S.IsCall = Rec.IsCall;
    S.IsRet = Rec.IsRet;
    S.IsIndirect = Rec.IsIndirect;
    S.IsOpaqueTerminator = Rec.IsOpaqueTerminator;
    S.IsResumableTerminator = Rec.IsResumableTerminator;
    S.IsNoReturnCall = Rec.IsNoReturnCall;
    S.IsInstructionGuard = Rec.IsInstructionGuard;
    S.BranchTarget = Rec.BranchTarget;
    S.JumpTableTargets = Targets;
    Snapshot.push_back(std::move(S));
  }
  return true;
}

static ResolverFlowGraph buildResolverFlowGraph(
    const std::vector<ResolverInsnSnapshot> &Insns,
    const std::set<va_t> &BlockStarts, const std::set<va_t> &PersistentRoots,
    const std::map<va_t, std::set<va_t>> &ConditionalCodeRefRoots,
    const std::function<std::optional<bool>(va_t, const std::set<va_t> *)>
        &IsTableStorage,
    size_t *GraphWorkBudget = nullptr, bool *AnalysisComplete = nullptr) {
  if (AnalysisComplete)
    *AnalysisComplete = false;
  auto consumeWork = [&](size_t Amount = 1) {
    return consumeResolverGraphWork(GraphWorkBudget, Amount);
  };
  auto consumeProduct = [&](size_t Count, size_t Cost) {
    if (!GraphWorkBudget)
      return true;
    if (Count != 0 && Cost > std::numeric_limits<size_t>::max() / Count) {
      *GraphWorkBudget = 0;
      return false;
    }
    return consumeWork(Count * Cost);
  };
  auto consumeLookup = [&](size_t Count) {
    return consumeWork(orderedSetLookupWork(Count));
  };
  auto consumeMapNodeInsert = [&](size_t Count) {
    const size_t Lookup = orderedSetLookupWork(Count);
    if (GraphWorkBudget && Lookup > std::numeric_limits<size_t>::max() - 5) {
      *GraphWorkBudget = 0;
      return false;
    }
    // Key and mapped-object construction/destruction plus the tree node's
    // allocation lifetime are paid before insertion.  Dynamic mapped payloads
    // (for example Grouped's vector elements) are charged separately.
    return consumeWork(Lookup + 5);
  };
  auto consumeSetNodeInsert = [&](size_t Count) {
    const size_t Lookup = orderedSetLookupWork(Count);
    if (GraphWorkBudget && Lookup > std::numeric_limits<size_t>::max() - 3) {
      *GraphWorkBudget = 0;
      return false;
    }
    return consumeWork(Lookup + 3);
  };
  constexpr size_t ProofPointKeyWork = 2;
  constexpr size_t ProofLocationWork = 2;
  auto consumeProofPointLookup = [&](size_t Count) {
    return consumeProduct(ProofPointKeyWork, orderedSetLookupWork(Count));
  };
  auto failIncomplete = [&]() { return ResolverFlowGraph{}; };
  ResolverFlowGraph Graph;
  // Snapshots normally arrive in address order. Walk block starts once per
  // grouping pass, with an ordinary lookup if an input moves backwards. Keep
  // the original lookup charges so refusal boundaries remain unchanged.
  auto UpperStart = BlockStarts.begin();
  va_t LastAddress = 0;
  auto blockStartAfter = [&](va_t Address) {
    if (Address < LastAddress)
      UpperStart = BlockStarts.upper_bound(Address);
    else
      while (UpperStart != BlockStarts.end() && *UpperStart <= Address)
        ++UpperStart;
    LastAddress = Address;
    return UpperStart;
  };
  std::pmr::map<va_t, size_t> GroupCounts{Graph.IndexStorage.get()};
  for (const ResolverInsnSnapshot &Insn : Insns) {
    if (!consumeWork() || !consumeLookup(BlockStarts.size()))
      return failIncomplete();
    auto BI = blockStartAfter(Insn.Addr);
    if (BI == BlockStarts.begin())
      continue;
    --BI;
    if (!consumeLookup(GroupCounts.size()))
      return failIncomplete();
    auto Count = ascendingLowerBound(GroupCounts, *BI);
    if (Count == GroupCounts.end() || Count->first != *BI) {
      if (!consumeWork(5))
        return failIncomplete();
      Count = GroupCounts.emplace_hint(Count, *BI, 0);
    }
    if (Count->second == std::numeric_limits<size_t>::max()) {
      if (GraphWorkBudget)
        *GraphWorkBudget = 0;
      return failIncomplete();
    }
    ++Count->second;
  }

  std::pmr::map<va_t, std::vector<const ResolverInsnSnapshot *>> Grouped{
      Graph.IndexStorage.get()};
  for (const auto &[Start, Count] : GroupCounts) {
    if (!consumeWork() || !consumeMapNodeInsert(Grouped.size()) ||
        !consumeProduct(Count, 2) || !consumeWork(2))
      return failIncomplete();
    auto Group = Grouped.emplace_hint(
        Grouped.end(), Start, std::vector<const ResolverInsnSnapshot *>{});
    Group->second.reserve(Count);
  }
  UpperStart = BlockStarts.begin();
  LastAddress = 0;
  auto GroupCursor = Grouped.begin();
  va_t PreviousGroupStart = 0;
  bool GroupsOrdered = true;
  for (const ResolverInsnSnapshot &Insn : Insns) {
    if (!consumeWork() || !consumeLookup(BlockStarts.size()))
      return failIncomplete();
    auto BI = blockStartAfter(Insn.Addr);
    if (BI == BlockStarts.begin())
      continue;
    --BI;
    if (!consumeLookup(Grouped.size()))
      return failIncomplete();
    // Group keys are frozen. Ordered snapshots advance this cursor at most
    // once per group. After a backwards start, keep ordinary lookups so an
    // oscillating input cannot repeatedly scan the whole map. Retain every
    // original lookup charge regardless of the physical lookup path.
    GroupsOrdered &= *BI >= PreviousGroupStart;
    PreviousGroupStart = *BI;
    if (GroupsOrdered) {
      while (GroupCursor != Grouped.end() && GroupCursor->first < *BI)
        ++GroupCursor;
    } else {
      GroupCursor = Grouped.find(*BI);
    }
    if (GroupCursor == Grouped.end() || GroupCursor->first != *BI)
      return failIncomplete();
    GroupCursor->second.push_back(&Insn);
  }

  std::pmr::map<va_t, int> StartToBlock{Graph.IndexStorage.get()};
  if (Grouped.size() > static_cast<size_t>(std::numeric_limits<int>::max()) ||
      !consumeProduct(Grouped.size(), 2) || !consumeProduct(Insns.size(), 2) ||
      !consumeWork(2))
    return failIncomplete();
  Graph.Blocks.reserve(Grouped.size());
  std::vector<std::pair<int, va_t>> LocalCallNextTargets;
  LocalCallNextTargets.reserve(Insns.size());
  for (const auto &[Start, Members] : Grouped) {
    if (!consumeWork() || !consumeMapNodeInsert(StartToBlock.size()))
      return failIncomplete();
    const int Id = static_cast<int>(Graph.Blocks.size());
    StartToBlock.emplace_hint(StartToBlock.end(), Start, Id);
    ResolverFlowBlock Block;
    Block.Start = Start;
    size_t BlockOpCount = 0;
    for (const ResolverInsnSnapshot *Insn : Members) {
      if (!consumeWork() ||
          Insn->Ops.size() >
              std::numeric_limits<size_t>::max() - BlockOpCount) {
        if (GraphWorkBudget)
          *GraphWorkBudget = 0;
        return failIncomplete();
      }
      BlockOpCount += Insn->Ops.size();
    }
    if (!consumeProduct(BlockOpCount, 2) || !consumeWork(2))
      return failIncomplete();
    Block.Ops.reserve(BlockOpCount);
    for (const ResolverInsnSnapshot *Insn : Members) {
      if (!consumeWork() ||
          (Insn->IsCall && !consumeProduct(Insn->Ops.size(), 1)))
        return failIncomplete();
      if (Insn->IsCall) {
        if (isExactLocalCallNext(*Insn)) {
          if (!consumeWork(4))
            return failIncomplete();
          LocalCallNextTargets.emplace_back(Id, Insn->Addr + Insn->Size);
        } else {
          Block.HasCall = true;
        }
      }
      Block.HasOpaqueTerminator |= Insn->IsOpaqueTerminator;
      Block.HasResumableTerminator |= Insn->IsResumableTerminator;
      if (!consumeMapNodeInsert(Graph.InsnToBlock.size()))
        return failIncomplete();
      Graph.InsnToBlock.emplace_hint(Graph.InsnToBlock.end(), Insn->Addr, Id);
      if (Insn->IsInstructionGuard) {
        if (!consumeSetNodeInsert(Graph.InstructionGuards.size()))
          return failIncomplete();
        Graph.InstructionGuards.emplace_hint(Graph.InstructionGuards.end(),
                                             Insn->Addr);
      }
      for (const LowOp &Op : Insn->Ops) {
        if (!consumeWork(10) || Op.NumInputs > std::size(Op.Inputs) ||
            (resolverExplicitInputCount(Op.Opcode) &&
             !resolverHasCompleteExplicitInputs(Op)))
          return failIncomplete();
        if (!consumeWork())
          return failIncomplete();
        if (Block.Ops.size() >=
            static_cast<size_t>(std::numeric_limits<int>::max()))
          return failIncomplete();
        const int OpIndex = static_cast<int>(Block.Ops.size());
        Block.Ops.push_back(Op);
        const detail::JumpTableProofPoint Point{Op.Addr, Op.Seq};
        if (!consumeProofPointLookup(Graph.AmbiguousPoints.size()))
          return failIncomplete();
        auto Ambiguous = Graph.AmbiguousPoints.lower_bound(Point);
        if (Ambiguous != Graph.AmbiguousPoints.end() && *Ambiguous == Point)
          continue;
        if (!consumeProofPointLookup(Graph.PointToOp.size()))
          return failIncomplete();
        auto chargeNew = [&] {
          return consumeProduct(ProofPointKeyWork + ProofLocationWork, 2) &&
                 consumeWork();
        };
        bool Duplicate;
        if (!Graph.PointToOp.record(Point, {Id, OpIndex}, chargeNew, Duplicate))
          return failIncomplete();
        if (!Duplicate)
          continue;
        if (!consumeProduct(ProofPointKeyWork, 2) || !consumeWork())
          return failIncomplete();
        Graph.AmbiguousPoints.emplace_hint(Ambiguous, Point);
      }
      Block.LastInsn = Insn;
    }
    Graph.Blocks.push_back(std::move(Block));
  }
  for (const auto &[BlockId, Next] : LocalCallNextTargets) {
    if (!consumeWork() || !consumeLookup(Graph.InsnToBlock.size()))
      return failIncomplete();
    if (!Graph.InsnToBlock.count(Next))
      Graph.Blocks[BlockId].HasCall = true;
  }

  auto blockAtInsn = [&](va_t Addr) -> int {
    auto It = Graph.InsnToBlock.find(Addr);
    return It == Graph.InsnToBlock.end() ? -1 : It->second;
  };
  auto addEdge = [&](int From, va_t Target, bool CountsExternal) {
    if (!consumeWork())
      return false;
    if (Target == InvalidVA)
      return true;
    if (!consumeLookup(Graph.InsnToBlock.size()))
      return false;
    const int To = blockAtInsn(Target);
    if (To < 0) {
      if (CountsExternal)
        ++Graph.Blocks[From].ExternalSuccs;
      return true;
    }
    auto &Succs = Graph.Blocks[From].Succs;
    for (int Existing : Succs) {
      if (!consumeWork())
        return false;
      if (Existing == To)
        return true;
    }
    Succs.push_back(To);
    return true;
  };

  for (int B = 0; B < static_cast<int>(Graph.Blocks.size()); ++B) {
    if (!consumeWork())
      return failIncomplete();
    ResolverFlowBlock &Block = Graph.Blocks[B];
    const ResolverInsnSnapshot *Rec = Block.LastInsn;
    if (!Rec)
      continue;
    size_t EdgeCapacity = 0;
    if (Rec->IsRet && Rec->IsCond && Rec->IsBranch) {
      EdgeCapacity = 1;
    } else if (!Rec->IsRet && Rec->IsBranch && Rec->IsIndirect) {
      EdgeCapacity = Rec->JumpTableTargets.size();
      if (Rec->IsCond) {
        if (EdgeCapacity == std::numeric_limits<size_t>::max()) {
          if (GraphWorkBudget)
            *GraphWorkBudget = 0;
          return failIncomplete();
        }
        ++EdgeCapacity;
      }
    } else if (!Rec->IsRet && Rec->IsBranch && !Rec->IsIndirect &&
               !Rec->IsCall) {
      EdgeCapacity = Rec->IsCond ? 2 : 1;
    } else if (!Rec->IsRet && (!Rec->IsBranch || Rec->IsCall) &&
               (!Rec->IsNoReturnCall || Rec->IsCond)) {
      EdgeCapacity = 1;
    }
    if (!consumeProduct(EdgeCapacity, 2) || !consumeWork(2))
      return failIncomplete();
    Block.Succs.reserve(EdgeCapacity);
    const va_t Fall = Rec->Addr + Rec->Size;
    if (Rec->IsRet && Rec->IsCond && Rec->IsBranch) {
      if (!addEdge(B, Rec->BranchTarget, true))
        return failIncomplete();
    } else if (Rec->IsRet) {
      // Terminal.
    } else if (Rec->IsBranch && Rec->IsIndirect) {
      if (Rec->IsCond && !addEdge(B, Fall, true))
        return failIncomplete();
      for (va_t Target : Rec->JumpTableTargets)
        if (!addEdge(B, Target, true))
          return failIncomplete();
    } else if (Rec->IsBranch && !Rec->IsIndirect && !Rec->IsCall) {
      if (Rec->IsCond && !addEdge(B, Fall, true))
        return failIncomplete();
      if (!addEdge(B, Rec->BranchTarget, true))
        return failIncomplete();
    } else if (!Rec->IsBranch || Rec->IsCall) {
      if ((!Rec->IsNoReturnCall || Rec->IsCond) && !addEdge(B, Fall, false))
        return failIncomplete();
    }
  }

  if (!consumeProduct(Graph.Blocks.size(), 3) || !consumeWork(2))
    return failIncomplete();
  std::vector<size_t> PredecessorCounts(Graph.Blocks.size(), 0);
  for (const ResolverFlowBlock &Block : Graph.Blocks) {
    if (!consumeWork())
      return failIncomplete();
    for (int Succ : Block.Succs) {
      if (!consumeWork())
        return failIncomplete();
      if (Succ < 0 || Succ >= static_cast<int>(PredecessorCounts.size()) ||
          PredecessorCounts[Succ] == std::numeric_limits<size_t>::max()) {
        if (GraphWorkBudget)
          *GraphWorkBudget = 0;
        return failIncomplete();
      }
      ++PredecessorCounts[Succ];
    }
  }
  for (size_t B = 0; B < Graph.Blocks.size(); ++B) {
    if (!consumeWork() || !consumeProduct(PredecessorCounts[B], 2) ||
        !consumeWork(2))
      return failIncomplete();
    Graph.Blocks[B].Preds.reserve(PredecessorCounts[B]);
  }
  for (int B = 0; B < static_cast<int>(Graph.Blocks.size()); ++B) {
    if (!consumeWork())
      return failIncomplete();
    for (int S : Graph.Blocks[B].Succs) {
      if (!consumeWork())
        return failIncomplete();
      // addEdge has already made every (B,S) pair unique, so rebuilding the
      // inverse relation needs no second quadratic vector search.
      Graph.Blocks[S].Preds.push_back(B);
    }
  }

  // Decoded instructions are retained across fixed-point rounds so a target
  // can be re-admitted without decoding churn.  They are not all roots: once
  // a provisional table slot is removed, its old case block (and any backedge
  // it contains) must disappear from the proof graph as well as from LowFunc.
  // Seed only durable roots and follow the current successor relation, whose
  // indirect edges already reflect the latest JumpTableTargets.
  if (!consumeProduct(Graph.Blocks.size(), 3) || !consumeWork(2))
    return failIncomplete();
  std::vector<bool> Reachable(Graph.Blocks.size(), false);
  std::list<int> Worklist;
  auto Enqueue = [&](int Block) {
    if (!consumeWork(3))
      return false;
    Worklist.push_back(Block);
    return true;
  };
  auto Flood = [&] {
    while (!Worklist.empty()) {
      if (!consumeWork())
        return false;
      const int Block = Worklist.front();
      Worklist.pop_front();
      for (int Succ : Graph.Blocks[Block].Succs) {
        if (!consumeWork())
          return false;
        if (Succ >= 0 && Succ < static_cast<int>(Graph.Blocks.size()) &&
            !Reachable[Succ]) {
          Reachable[Succ] = true;
          if (!Enqueue(Succ))
            return false;
        }
      }
    }
    return true;
  };
  std::set<va_t> ActiveTableOwners;
  std::set<int> ActiveRootBlocks;
  for (;;) {
    if (!consumeWork(Reachable.size()))
      return failIncomplete();
    std::fill(Reachable.begin(), Reachable.end(), false);
    Worklist.clear();
    if (!consumeWork(ActiveRootBlocks.size()))
      return failIncomplete();
    ActiveRootBlocks.clear();
    for (va_t Root : PersistentRoots) {
      if (!consumeWork() || !consumeLookup(StartToBlock.size()))
        return failIncomplete();
      auto It = StartToBlock.find(Root);
      if (It == StartToBlock.end())
        continue;
      if (!consumeLookup(ActiveRootBlocks.size()))
        return failIncomplete();
      auto ActiveRoot = ActiveRootBlocks.lower_bound(It->second);
      if (ActiveRoot == ActiveRootBlocks.end() || *ActiveRoot != It->second) {
        if (!consumeWork(3))
          return failIncomplete();
        ActiveRootBlocks.emplace_hint(ActiveRoot, It->second);
      }
      if (!Reachable[It->second]) {
        Reachable[It->second] = true;
        if (!Enqueue(It->second))
          return failIncomplete();
      }
    }
    if (!Flood())
      return failIncomplete();
    for (bool Added = true; Added;) {
      Added = false;
      for (const auto &[Target, Sources] : ConditionalCodeRefRoots) {
        if (!consumeWork())
          return failIncomplete();
        if (IsTableStorage) {
          const std::optional<bool> Owned =
              IsTableStorage(Target, &ActiveTableOwners);
          if (!Owned)
            return failIncomplete();
          if (*Owned)
            continue;
        }
        if (!consumeLookup(StartToBlock.size()))
          return failIncomplete();
        auto TargetBlock = StartToBlock.find(Target);
        if (TargetBlock == StartToBlock.end())
          continue;
        bool HasReachableSource = false;
        for (va_t Source : Sources) {
          if (!consumeWork() || !consumeLookup(Graph.InsnToBlock.size()))
            return failIncomplete();
          auto SourceBlock = Graph.InsnToBlock.find(Source);
          if (SourceBlock != Graph.InsnToBlock.end() &&
              Reachable[SourceBlock->second]) {
            HasReachableSource = true;
            break;
          }
        }
        if (!HasReachableSource)
          continue;
        if (!consumeLookup(ActiveRootBlocks.size()))
          return failIncomplete();
        auto ActiveRoot = ActiveRootBlocks.lower_bound(TargetBlock->second);
        if (ActiveRoot == ActiveRootBlocks.end() ||
            *ActiveRoot != TargetBlock->second) {
          if (!consumeWork(3))
            return failIncomplete();
          ActiveRootBlocks.emplace_hint(ActiveRoot, TargetBlock->second);
        }
        if (Reachable[TargetBlock->second])
          continue;
        Reachable[TargetBlock->second] = true;
        if (!Enqueue(TargetBlock->second))
          return failIncomplete();
        Added = true;
      }
      if (!Flood())
        return failIncomplete();
    }

    bool OwnerAdded = false;
    for (const ResolverInsnSnapshot &Insn : Insns) {
      if (!consumeWork())
        return failIncomplete();
      if (Insn.JumpTableTargets.empty())
        continue;
      if (!consumeLookup(Graph.InsnToBlock.size()))
        return failIncomplete();
      auto It = Graph.InsnToBlock.find(Insn.Addr);
      if (It != Graph.InsnToBlock.end() && Reachable[It->second]) {
        if (!consumeLookup(ActiveTableOwners.size()))
          return failIncomplete();
        auto Owner = ActiveTableOwners.lower_bound(Insn.Addr);
        if (Owner == ActiveTableOwners.end() || *Owner != Insn.Addr) {
          if (!consumeWork(3))
            return failIncomplete();
          ActiveTableOwners.emplace_hint(Owner, Insn.Addr);
          OwnerAdded = true;
        }
      }
    }
    if (!OwnerAdded)
      break;
  }
  if (!consumeProduct(ActiveRootBlocks.size(), 3) || !consumeWork(2))
    return failIncomplete();
  Graph.RootBlocks.assign(ActiveRootBlocks.begin(), ActiveRootBlocks.end());

  bool NeedsPruning = false;
  size_t ReachableCount = 0;
  for (bool IsReachable : Reachable) {
    if (!consumeWork())
      return failIncomplete();
    NeedsPruning |= !IsReachable;
    ReachableCount += IsReachable ? 1 : 0;
  }
  if (NeedsPruning) {
    if (!consumeProduct(Graph.Blocks.size(), 3) || !consumeWork(2) ||
        !consumeProduct(ReachableCount, 2) || !consumeWork(2))
      return failIncomplete();
    std::vector<int> OldToNew(Graph.Blocks.size(), -1);
    std::vector<ResolverFlowBlock> Pruned;
    Pruned.reserve(ReachableCount);
    for (size_t Old = 0; Old < Graph.Blocks.size(); ++Old) {
      if (!consumeWork())
        return failIncomplete();
      if (!Reachable[Old])
        continue;
      OldToNew[Old] = static_cast<int>(Pruned.size());
      Pruned.push_back(std::move(Graph.Blocks[Old]));
    }
    for (ResolverFlowBlock &Block : Pruned) {
      if (!consumeWork())
        return failIncomplete();
      std::vector<int> Succs;
      if (!consumeProduct(Block.Succs.size(), 2) || !consumeWork(2))
        return failIncomplete();
      Succs.reserve(Block.Succs.size());
      for (int Succ : Block.Succs) {
        if (!consumeWork())
          return failIncomplete();
        if (Succ >= 0 && Succ < static_cast<int>(OldToNew.size()) &&
            OldToNew[Succ] >= 0)
          Succs.push_back(OldToNew[Succ]);
      }
      Block.Succs = std::move(Succs);
      Block.Preds.clear();
    }
    for (size_t Block = 0; Block < Pruned.size(); ++Block) {
      if (!consumeWork())
        return failIncomplete();
      for (int Succ : Pruned[Block].Succs) {
        if (!consumeWork())
          return failIncomplete();
        if (!consumeWork(2))
          return failIncomplete();
        Pruned[Succ].Preds.push_back(static_cast<int>(Block));
      }
    }

    for (auto It = Graph.InsnToBlock.begin(); It != Graph.InsnToBlock.end();) {
      if (!consumeWork())
        return failIncomplete();
      const int Old = It->second;
      if (Old < 0 || Old >= static_cast<int>(OldToNew.size()) ||
          OldToNew[Old] < 0)
        It = Graph.InsnToBlock.erase(It);
      else {
        It->second = OldToNew[Old];
        ++It;
      }
    }
    if (!consumeWork(Graph.PointToOp.size()))
      return failIncomplete();
    Graph.PointToOp.remap(OldToNew);
    for (auto It = Graph.InstructionGuards.begin();
         It != Graph.InstructionGuards.end();) {
      if (!consumeWork() || !consumeLookup(Graph.InsnToBlock.size()))
        return failIncomplete();
      if (!Graph.InsnToBlock.count(*It))
        It = Graph.InstructionGuards.erase(It);
      else
        ++It;
    }
    if (!consumeProduct(Graph.RootBlocks.size(), 2) || !consumeWork(2))
      return failIncomplete();
    std::vector<int> RemappedRoots;
    RemappedRoots.reserve(Graph.RootBlocks.size());
    for (int Root : Graph.RootBlocks) {
      if (!consumeWork())
        return failIncomplete();
      if (Root < 0 || Root >= static_cast<int>(OldToNew.size()) ||
          OldToNew[Root] < 0)
        continue;
      bool Duplicate = false;
      for (int Existing : RemappedRoots) {
        if (!consumeWork())
          return failIncomplete();
        if (Existing == OldToNew[Root]) {
          Duplicate = true;
          break;
        }
      }
      if (!Duplicate)
        RemappedRoots.push_back(OldToNew[Root]);
    }
    Graph.RootBlocks = std::move(RemappedRoots);
    Graph.Blocks = std::move(Pruned);
  }
  if (AnalysisComplete)
    *AnalysisComplete = true;
  return Graph;
}

struct ResolverValueExpr;
using ResolverValue = std::shared_ptr<const ResolverValueExpr>;

struct ResolverScalarModelOrigin {
  RelocatedInstructionScalarModelOccurrence::ModelKind Model =
      RelocatedInstructionScalarModelOccurrence::ModelKind::I386ELFGOTBaseZero;
  va_t FieldVA = InvalidVA;
  va_t InstructionAddr = InvalidVA;
  int OpSeq = -1;
  uint8_t Width = 0;

  bool operator==(const ResolverScalarModelOrigin &Other) const = default;
};

enum class ResolverConstraintKind : uint8_t {
  None,
  Equal,
  NotEqual,
  UnsignedLessThan,
  UnsignedLessOrEqual,
  UnsignedGreaterThan,
  UnsignedGreaterOrEqual,
};

struct ResolverValueExpr {
  enum class Kind : uint8_t {
    Root,
    // One stable occurrence whose incoming dependency graph was not resolved.
    // Its numeric bits remain unconstrained, but it cannot prove independence.
    UnresolvedRoot,
    Constant,
    Zero,
    ZeroExtend,
    SignExtend,
    Slice,
    Constraint,
    Merge,
    Transform,
  } K = Kind::Root;
  uint16_t Size = 0;
  uint16_t SliceOffset = 0;
  uint64_t Constant = 0;
  ConstantAddressProvenance Provenance = ConstantAddressProvenance::Unknown;
  uint64_t AddressOwnerVA = InvalidVA;
  std::string Root;
  NdOp Opcode = NdOp::NOP;
  bool HasOpcode = false;
  ResolverConstraintKind ConstraintKind = ResolverConstraintKind::None;
  bool ContainsMerge = false;
  bool ContainsPredecessorMerge = false;
  bool ContainsUnresolvedDependencies = false;
  std::optional<ResolverScalarModelOrigin> ScalarModelOrigin;
  ResolverValue Input;
  std::vector<ResolverValue> Inputs;
  // On a SELECT's two arms read as a predicate, what chooses the first arm.
  ResolverValue SelectCondition;

  void includePropertiesOf(const ResolverValue &Value) {
    if (!Value) {
      ContainsUnresolvedDependencies = true;
      return;
    }
    ContainsMerge |= Value->ContainsMerge;
    ContainsPredecessorMerge |= Value->ContainsPredecessorMerge;
    ContainsUnresolvedDependencies |= Value->ContainsUnresolvedDependencies;
  }
};

static bool readsAArch64VirtualInterruptType(const ResolverValueExpr &Expr) {
  if (Expr.Opcode != NdOp::INTRINSIC || Expr.Size != 8 ||
      Expr.Inputs.size() != 2)
    return false;
  const auto &ID = Expr.Inputs[0];
  const auto &Reg = Expr.Inputs[1];
  return ID->K == ResolverValueExpr::Kind::Constant &&
         ID->Size == sizeof(Intrinsic) &&
         ID->Constant == static_cast<unsigned>(Intrinsic::Mrs) &&
         Reg->K == ResolverValueExpr::Kind::Constant && Reg->Size == 2 &&
         Reg->Provenance == ConstantAddressProvenance::Scalar &&
         Reg->Constant == AARCH64_SYSREG_ICH_VTR_EL2;
}

static ResolverValue resolverRoot(uint16_t Size, std::string Root,
                                  bool Unresolved = false) {
  auto E = std::make_shared<ResolverValueExpr>();
  E->K = Unresolved ? ResolverValueExpr::Kind::UnresolvedRoot
                    : ResolverValueExpr::Kind::Root;
  E->ContainsUnresolvedDependencies = Unresolved;
  E->Size = Size;
  E->Root = std::move(Root);
  return E;
}

static uint64_t resolverWidthMask(uint16_t Size) {
  if (Size == 0)
    return 0;
  if (Size >= sizeof(uint64_t))
    return std::numeric_limits<uint64_t>::max();
  return (uint64_t{1} << (Size * 8)) - 1;
}

static ResolverValue resolverConstant(
    uint64_t Value, uint16_t Size, ConstantAddressProvenance Provenance,
    uint64_t AddressOwnerVA = InvalidVA,
    std::optional<ResolverScalarModelOrigin> ScalarModelOrigin = std::nullopt) {
  // NdVar constants store an unsigned 64-bit payload, including the literal
  // shift counts in x64's 128-bit dividend construction.
  if (Size == 0 || Size > 2 * sizeof(uint64_t))
    return {};
  auto E = std::make_shared<ResolverValueExpr>();
  E->K = ResolverValueExpr::Kind::Constant;
  E->Size = Size;
  E->Constant = Value & resolverWidthMask(Size);
  E->Provenance = Provenance;
  E->AddressOwnerVA = AddressOwnerVA;
  E->ScalarModelOrigin = std::move(ScalarModelOrigin);
  return E;
}

static ResolverValue resolverZero(uint16_t Size) {
  auto E = std::make_shared<ResolverValueExpr>();
  E->K = ResolverValueExpr::Kind::Zero;
  E->Size = Size;
  return E;
}

static ResolverValue resolverConstraint(const ResolverValue &Input,
                                        uint64_t Constant,
                                        ResolverConstraintKind Kind) {
  if (!Input || Input->Size == 0 || Input->Size > sizeof(uint64_t) ||
      Kind == ResolverConstraintKind::None)
    return {};
  auto E = std::make_shared<ResolverValueExpr>();
  E->K = ResolverValueExpr::Kind::Constraint;
  E->Size = Input->Size;
  E->Constant = Constant & resolverWidthMask(Input->Size);
  E->ConstraintKind = Kind;
  E->includePropertiesOf(Input);
  E->Input = Input;
  return E;
}

static ResolverValue resolverMerge(uint16_t Size, std::string Root,
                                   std::vector<ResolverValue> Inputs) {
  if (Size == 0 || Inputs.empty())
    return {};
  auto E = std::make_shared<ResolverValueExpr>();
  E->K = ResolverValueExpr::Kind::Merge;
  E->ContainsMerge = true;
  E->ContainsPredecessorMerge =
      Root.starts_with("PB:") || Root.starts_with("M:");
  for (const auto &Input : Inputs)
    E->includePropertiesOf(Input);
  E->Size = Size;
  E->Root = std::move(Root);
  E->Inputs = std::move(Inputs);
  return E;
}

static ResolverValue
resolverTransform(uint16_t Size, std::string Root,
                  std::vector<ResolverValue> Inputs,
                  std::optional<NdOp> Opcode = std::nullopt) {
  if (Size == 0 || Inputs.empty())
    return {};
  auto E = std::make_shared<ResolverValueExpr>();
  E->K = ResolverValueExpr::Kind::Transform;
  for (const auto &Input : Inputs)
    E->includePropertiesOf(Input);
  E->Size = Size;
  E->Root = std::move(Root);
  if (Opcode) {
    E->Opcode = *Opcode;
    E->HasOpcode = true;
  }
  E->Inputs = std::move(Inputs);
  return E;
}

template <typename ConsumeWorkFn>
static bool consumeResolverProduct(size_t Count, size_t Cost,
                                   ConsumeWorkFn &&ConsumeWork) {
  if (Count != 0 && Cost > std::numeric_limits<size_t>::max() / Count)
    return ConsumeWork(std::numeric_limits<size_t>::max());
  return ConsumeWork(Count * Cost);
}

template <typename ConsumeWorkFn>
static ResolverValue budgetedResolverRoot(uint16_t Size, std::string_view Root,
                                          ConsumeWorkFn &&ConsumeWork,
                                          bool Unresolved = false) {
  // Pay the shared node/control-block lifetime and the retained Root buffer
  // before either allocation.  The caller has already paid to format Root.
  if (!consumeResolverProduct(Root.size(), 2, ConsumeWork) || !ConsumeWork(5))
    return {};
  return resolverRoot(Size, std::string(Root), Unresolved);
}

template <typename ConsumeWorkFn>
static ResolverValue budgetedResolverConstant(
    uint64_t Value, uint16_t Size, ConstantAddressProvenance Provenance,
    uint64_t AddressOwnerVA, ConsumeWorkFn &&ConsumeWork,
    std::optional<ResolverScalarModelOrigin> ScalarModelOrigin = std::nullopt) {
  if (!ConsumeWork(3))
    return {};
  return resolverConstant(Value, Size, Provenance, AddressOwnerVA,
                          std::move(ScalarModelOrigin));
}

template <typename ConsumeWorkFn>
static ResolverValue budgetedResolverZero(uint16_t Size,
                                          ConsumeWorkFn &&ConsumeWork) {
  if (!ConsumeWork(3))
    return {};
  return resolverZero(Size);
}

template <typename ConsumeWorkFn>
static ResolverValue budgetedResolverConstraint(const ResolverValue &Input,
                                                uint64_t Constant,
                                                ResolverConstraintKind Kind,
                                                ConsumeWorkFn &&ConsumeWork) {
  // Pay the shared node/control-block lifetime and the retained input edge
  // before allocating the path-constrained value wrapper.
  if (!ConsumeWork(4))
    return {};
  return resolverConstraint(Input, Constant, Kind);
}

template <typename ConsumeWorkFn>
static ResolverValue budgetedResolverMerge(uint16_t Size, std::string_view Root,
                                           std::vector<ResolverValue> &&Inputs,
                                           ConsumeWorkFn &&ConsumeWork) {
  if (!ConsumeWork(Inputs.size()) ||
      !consumeResolverProduct(Root.size(), 2, ConsumeWork) || !ConsumeWork(5))
    return {};
  return resolverMerge(Size, std::string(Root), std::move(Inputs));
}

template <typename ConsumeWorkFn>
static ResolverValue budgetedResolverTransform(
    uint16_t Size, std::string_view Root, std::vector<ResolverValue> &&Inputs,
    std::optional<NdOp> Opcode, ConsumeWorkFn &&ConsumeWork) {
  // The retained node caches whether any nested input is a merge so exact
  // query replay can remain O(1).  Charge that source scan before allocating
  // the transform node.
  if (!ConsumeWork(Inputs.size()) ||
      !consumeResolverProduct(Root.size(), 2, ConsumeWork) || !ConsumeWork(5))
    return {};
  return resolverTransform(Size, std::string(Root), std::move(Inputs), Opcode);
}

struct ResolverRootKey {
  std::array<char, 256> Storage;
  size_t Length;

  std::string_view view() const { return {Storage.data(), Length}; }
};

template <typename ConsumeWorkFn>
static bool makeResolverRootKey(ResolverRootKey &Key, std::string_view Prefix,
                                std::initializer_list<uint64_t> Fields,
                                ConsumeWorkFn &&ConsumeWork,
                                bool *AnalysisIncomplete = nullptr,
                                bool Materialize = true) {
  constexpr size_t MaxFieldWork = 21; // ':' plus uint64_t decimal digits.
  if (!consumeResolverProduct(Fields.size(), MaxFieldWork, ConsumeWork) ||
      !ConsumeWork(Prefix.size()))
    return false;
  if (Prefix.size() > Key.Storage.size() ||
      Fields.size() > (Key.Storage.size() - Prefix.size()) / MaxFieldWork) {
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    (void)ConsumeWork(std::numeric_limits<size_t>::max());
    return false;
  }
  // A single arm cannot create a merge root. Still charge the complete
  // recipe and check the size before skipping its decimal spelling.
  if (!Materialize) {
    Key.Length = 0;
    return true;
  }
  std::copy(Prefix.begin(), Prefix.end(), Key.Storage.begin());
  char *Out = Key.Storage.data() + Prefix.size();
  char *const End = Key.Storage.data() + Key.Storage.size();
  for (uint64_t Field : Fields) {
    if (Out == End) {
      if (AnalysisIncomplete)
        *AnalysisIncomplete = true;
      return false;
    }
    *Out++ = ':';
    const auto Converted = std::to_chars(Out, End, Field);
    if (Converted.ec != std::errc{}) {
      if (AnalysisIncomplete)
        *AnalysisIncomplete = true;
      return false;
    }
    Out = Converted.ptr;
  }
  Key.Length = static_cast<size_t>(Out - Key.Storage.data());
  return true;
}

template <typename ConsumeWorkFn>
static bool budgetedResolverRootsEqual(const std::string &A,
                                       const std::string &B,
                                       ConsumeWorkFn &&ConsumeWork) {
  return A.size() == B.size() && ConsumeWork(A.size()) && A == B;
}

static ResolverValue
resolverExtend(const ResolverValue &Input, uint16_t Size, bool Signed,
               llvm::function_ref<bool(size_t)> ConsumeWork = {},
               bool *AnalysisIncomplete = nullptr) {
  // One walk owns the input DAG. Only exact identities are queried and no
  // iterator crosses a recursive call. Keep the logical evidence charges
  // below independent of the storage and its iteration order.
  llvm::SmallDenseMap<const ResolverValueExpr *, ResolverValue, 8> Memo;
  auto incomplete = [&]() {
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return ResolverValue{};
  };
  auto consume = [&](size_t Amount = 1) {
    if (!ConsumeWork || ConsumeWork(Amount))
      return true;
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return false;
  };
  auto consumeMemoLookup = [&](size_t Count) {
    return consume(orderedSetLookupWork(Count));
  };
  auto consumeMemoInsert = [&](size_t Count) {
    const size_t Lookup = orderedSetLookupWork(Count);
    if (Lookup > std::numeric_limits<size_t>::max() - 5)
      return consume(std::numeric_limits<size_t>::max());
    return consume(Lookup + 5);
  };
  // This recursive walk never escapes. Keep its closure on the stack instead
  // of allocating a type-erased self-reference for every width query.
  auto Extend = [&](auto &&Self, const ResolverValue &Node,
                    unsigned Depth) -> ResolverValue {
    if (Depth > limits::kMaxJumpTableGuardExpressionDepth)
      return incomplete();
    if (!consume())
      return {};
    if (!Node || Node->Size == 0 || Size < Node->Size)
      return {};
    if (Size == Node->Size)
      return Node;
    if (!consumeMemoLookup(Memo.size()))
      return {};
    if (auto It = Memo.find(Node.get()); It != Memo.end())
      return It->second;
    // The final result cannot be looked up again in this walk. Keep
    // the exact insertion charge, but only retain reusable subexpressions.
    const auto remember = [&](ResolverValue Result) -> ResolverValue {
      if (!Result || !consumeMemoInsert(Memo.size()))
        return {};
      if (Depth != 0)
        Memo.try_emplace(Node.get(), Result);
      return Result;
    };
    if (Node->K == ResolverValueExpr::Kind::Zero) {
      return remember(budgetedResolverZero(Size, consume));
    }
    if (Node->K == ResolverValueExpr::Kind::Constant &&
        (!Signed || Size <= sizeof(uint64_t))) {
      uint64_t Value = Node->Constant & resolverWidthMask(Node->Size);
      if (Signed && Node->Size < sizeof(uint64_t)) {
        const unsigned Bits = Node->Size * 8;
        const uint64_t Sign = uint64_t{1} << (Bits - 1);
        if (Value & Sign)
          Value |= ~resolverWidthMask(Node->Size);
      }
      return remember(budgetedResolverConstant(Value, Size, Node->Provenance,
                                               Node->AddressOwnerVA, consume,
                                               Node->ScalarModelOrigin));
    }
    if (Node->K == ResolverValueExpr::Kind::Constraint && Node->Input) {
      ResolverValue Extended = Self(Self, Node->Input, Depth + 1);
      if (!Extended)
        return {};
      // Every comparison survives either extension of both its sides. A sign
      // extension maps the low half of the range to itself and the high half
      // to the top of the wider one, so it keeps the unsigned order as well.
      // A value past 64 bits has no constraint of its own.
      if (Size > sizeof(uint64_t))
        return remember(std::move(Extended));
      uint64_t ExtendedConstant =
          Node->Constant & resolverWidthMask(Node->Size);
      if (Signed && Node->Size < sizeof(uint64_t)) {
        const unsigned Bits = Node->Size * 8;
        const uint64_t Sign = uint64_t{1} << (Bits - 1);
        if (ExtendedConstant & Sign)
          ExtendedConstant |= ~resolverWidthMask(Node->Size);
      }
      return remember(budgetedResolverConstraint(
          Extended, ExtendedConstant, Node->ConstraintKind, consume));
    }
    if (Node->K == ResolverValueExpr::Kind::Merge) {
      if (!consumeResolverProduct(Node->Inputs.size(), 2, consume) ||
          !consume(2))
        return {};
      std::vector<ResolverValue> Inputs;
      Inputs.reserve(Node->Inputs.size());
      for (const ResolverValue &Arm : Node->Inputs) {
        ResolverValue Extended = Self(Self, Arm, Depth + 1);
        if (!Extended || !consume())
          return {};
        Inputs.push_back(std::move(Extended));
      }
      return remember(
          budgetedResolverMerge(Size, Node->Root, std::move(Inputs), consume));
    }
    // Canonicalize consecutive extensions with the same signedness.  The
    // machine value of zext(zext(x, A), B) is zext(x, B), and likewise for two
    // sign extensions.  Keeping the redundant middle width in the symbolic
    // identity made an explicit `movzbl %al,%eax` followed by the architectural
    // EAX-to-RAX zero extension differ from a guard on AL even though an AH
    // write between them is provably non-overlapping.
    if (Node->Input &&
        ((!Signed && Node->K == ResolverValueExpr::Kind::ZeroExtend) ||
         (Signed && Node->K == ResolverValueExpr::Kind::SignExtend))) {
      ResolverValue Result = Self(Self, Node->Input, Depth + 1);
      return Result ? remember(std::move(Result)) : ResolverValue{};
    }
    if (!consume(4))
      return {};
    auto E = std::make_shared<ResolverValueExpr>();
    E->K = Signed ? ResolverValueExpr::Kind::SignExtend
                  : ResolverValueExpr::Kind::ZeroExtend;
    E->Size = Size;
    E->includePropertiesOf(Node);
    E->Input = Node;
    return remember(std::move(E));
  };
  return Extend(Extend, Input, 0);
}

static bool isRoleNeutralNumericOccurrence(const ResolverValue &Value) {
  return Value && Value->K == ResolverValueExpr::Kind::Constant &&
         Value->Provenance == ConstantAddressProvenance::Unknown &&
         Value->AddressOwnerVA == InvalidVA && !Value->ScalarModelOrigin &&
         !Value->Input && Value->Inputs.empty() && Value->Root.empty();
}

template <typename SameAllowedValueFn, typename ConsumeWorkFn>
static bool resolverNumericOccurrenceExtensionMatches(
    const ResolverValue &Value, const ResolverValue &Allowed, bool Signed,
    bool RequireExactAddressOwner, SameAllowedValueFn &&SameAllowedValue,
    ConsumeWorkFn &&ConsumeWork, bool *AnalysisIncomplete = nullptr) {
  if (!Value || !Allowed || Value->Size == Allowed->Size)
    return false;

  const bool ValueIsSmaller = Value->Size < Allowed->Size;
  const ResolverValue &Smaller = ValueIsSmaller ? Value : Allowed;
  const ResolverValue &Larger = ValueIsSmaller ? Allowed : Value;
  if (!isRoleNeutralNumericOccurrence(Smaller))
    return false;

  // Decoder literals are role-neutral until an operation consumes them.  At
  // this exact numeric query, promote only the plain leaf occurrence to the
  // scalar role before applying the query-authorized virtual extension.  Do
  // not mutate the original expression: Unknown-to-Unknown architectural
  // transports must continue to use the ordinary structural path above.
  ResolverValue Scalar = budgetedResolverConstant(
      Smaller->Constant, Smaller->Size, ConstantAddressProvenance::Scalar,
      InvalidVA, ConsumeWork);
  if (!Scalar) {
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return false;
  }
  ResolverValue Extended = resolverExtend(
      std::move(Scalar), Larger->Size, Signed,
      std::forward<ConsumeWorkFn>(ConsumeWork), AnalysisIncomplete);
  if (!Extended)
    return false;
  return ValueIsSmaller
             ? SameAllowedValue(Extended, Allowed, RequireExactAddressOwner)
             : SameAllowedValue(Value, Extended, RequireExactAddressOwner);
}

/// Whether the low \p Size bytes of a constrained value compare with the low
/// bytes of the constraint's number as the whole value does with all of it.
static bool lowBytesKeepConstraint(const ResolverValueExpr &Constraint,
                                   uint16_t Size) {
  const uint64_t Number = Constraint.Constant;
  const uint64_t Low = Number & resolverWidthMask(Size);
  // No value up to such a bound has a bit above its low bytes.
  if (Number == Low &&
      (Constraint.ConstraintKind == ResolverConstraintKind::UnsignedLessThan ||
       Constraint.ConstraintKind ==
           ResolverConstraintKind::UnsignedLessOrEqual))
    return true;
  // An extension of the low bytes keeps their order (resolverExtend), so it
  // stands for them where it also makes the number.
  const ResolverValueExpr *Value = Constraint.Input.get();
  while (Value && Value->K == ResolverValueExpr::Kind::Constraint)
    Value = Value->Input.get();
  if (!Value || !Value->Input || Value->Input->Size > Size ||
      Size >= sizeof(uint64_t))
    return false;
  if (Value->K == ResolverValueExpr::Kind::ZeroExtend)
    return Number == Low;
  if (Value->K != ResolverValueExpr::Kind::SignExtend ||
      Constraint.Size > sizeof(uint64_t))
    return false;
  const uint64_t Signed =
      static_cast<uint64_t>(llvm::SignExtend64(Low, Size * 8));
  return ((Signed ^ Number) & resolverWidthMask(Constraint.Size)) == 0;
}

static ResolverValue
resolverSlice(const ResolverValue &Input, uint16_t Offset, uint16_t Size,
              llvm::function_ref<bool(size_t)> ConsumeWork = {},
              bool *AnalysisIncomplete = nullptr) {
  using SliceMemoKey = std::pair<const ResolverValueExpr *, uint16_t>;
  // A shared node may be sliced at different offsets in the same walk.
  llvm::SmallDenseMap<SliceMemoKey, ResolverValue, 8> Memo;
  auto incomplete = [&]() {
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return ResolverValue{};
  };
  auto consume = [&](size_t Amount = 1) {
    if (!ConsumeWork || ConsumeWork(Amount))
      return true;
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return false;
  };
  constexpr size_t SliceMemoKeyWork = 2;
  auto consumeMemoLookup = [&](size_t Count) {
    const size_t Lookup = orderedSetLookupWork(Count);
    if (Lookup > std::numeric_limits<size_t>::max() / SliceMemoKeyWork)
      return consume(std::numeric_limits<size_t>::max());
    return consume(SliceMemoKeyWork * Lookup);
  };
  auto consumeMemoInsert = [&](size_t Count) {
    const size_t Lookup = orderedSetLookupWork(Count);
    constexpr size_t RetainedWork = SliceMemoKeyWork * 2 + 3;
    if (Lookup >
        (std::numeric_limits<size_t>::max() - RetainedWork) / SliceMemoKeyWork)
      return consume(std::numeric_limits<size_t>::max());
    return consume(SliceMemoKeyWork * Lookup + RetainedWork);
  };
  auto Slice = [&](auto &&Self, const ResolverValue &Node,
                   uint16_t CurrentOffset, unsigned Depth) -> ResolverValue {
    if (Depth > limits::kMaxJumpTableGuardExpressionDepth)
      return incomplete();
    if (!consume())
      return {};
    if (!Node || Size == 0 || uint32_t(CurrentOffset) + Size > Node->Size)
      return {};
    if (CurrentOffset == 0 && Size == Node->Size)
      return Node;
    const SliceMemoKey MemoKey{Node.get(), CurrentOffset};
    if (!consumeMemoLookup(Memo.size()))
      return {};
    if (auto It = Memo.find(MemoKey); It != Memo.end())
      return It->second;
    // The final result cannot be looked up again in this walk. Keep
    // the exact insertion charge, but only retain reusable subexpressions.
    const auto remember = [&](ResolverValue Result) -> ResolverValue {
      if (!Result || !consumeMemoInsert(Memo.size()))
        return {};
      if (Depth != 0)
        Memo.try_emplace(MemoKey, Result);
      return Result;
    };
    if (Node->K == ResolverValueExpr::Kind::Zero) {
      return remember(budgetedResolverZero(Size, consume));
    }
    if (Node->K == ResolverValueExpr::Kind::Constant) {
      const uint64_t SlicedConstant =
          CurrentOffset >= sizeof(uint64_t)
              ? 0
              : Node->Constant >> (unsigned(CurrentOffset) * 8u);
      ConstantAddressProvenance Provenance = Node->Provenance;
      uint64_t Owner = Node->AddressOwnerVA;
      if (CurrentOffset != 0 || Size != Node->Size) {
        if (isAddressProvenance(Provenance))
          Provenance = ConstantAddressProvenance::AddressFragment;
        Owner = InvalidVA;
      }
      return remember(budgetedResolverConstant(SlicedConstant, Size, Provenance,
                                               Owner, consume));
    }
    if (Node->K == ResolverValueExpr::Kind::Constraint && Node->Input) {
      ResolverValue Sliced = Self(Self, Node->Input, CurrentOffset, Depth + 1);
      if (!Sliced)
        return {};
      // Equality implies equality of every slice. Any other comparison holds
      // for the low bytes only where those left out cannot change its truth.
      if (Node->ConstraintKind != ResolverConstraintKind::Equal &&
          (CurrentOffset != 0 || !lowBytesKeepConstraint(*Node, Size)))
        return remember(std::move(Sliced));
      const uint64_t SlicedConstant =
          CurrentOffset >= sizeof(uint64_t)
              ? 0
              : Node->Constant >> (unsigned(CurrentOffset) * 8u);
      return remember(budgetedResolverConstraint(
          Sliced, SlicedConstant, Node->ConstraintKind, consume));
    }
    if (Node->K == ResolverValueExpr::Kind::Merge) {
      if (!consumeResolverProduct(Node->Inputs.size(), 2, consume) ||
          !consume(2))
        return {};
      std::vector<ResolverValue> Inputs;
      Inputs.reserve(Node->Inputs.size());
      for (const ResolverValue &Arm : Node->Inputs) {
        ResolverValue Sliced = Self(Self, Arm, CurrentOffset, Depth + 1);
        if (!Sliced || !consume())
          return {};
        Inputs.push_back(std::move(Sliced));
      }
      // A named Merge identifies a byte lane, not every slice of its
      // container.  Preserve the root for a low slice (needed to match the
      // zero-extended operand), but give each nonzero offset its own identity.
      ResolverRootKey SliceRootKey;
      std::string_view SliceRoot = Node->Root;
      if (CurrentOffset != 0 && !SliceRoot.empty()) {
        if (!makeResolverRootKey(SliceRootKey, SliceRoot, {CurrentOffset},
                                 consume, AnalysisIncomplete))
          return {};
        SliceRoot = SliceRootKey.view();
      }
      return remember(
          budgetedResolverMerge(Size, SliceRoot, std::move(Inputs), consume));
    }
    if (CurrentOffset == 0 && Node->Input &&
        (Node->K == ResolverValueExpr::Kind::ZeroExtend ||
         Node->K == ResolverValueExpr::Kind::SignExtend) &&
        Size >= Node->Input->Size) {
      // A low slice through nested extensions keeps only the requested
      // width. This also preserves a count's byte-sized result when a 32-bit
      // architectural write has widened that result all the way to 64 bits.
      ResolverValue Result =
          Size == Node->Input->Size
              ? Node->Input
              : resolverExtend(Node->Input, Size,
                               Node->K == ResolverValueExpr::Kind::SignExtend,
                               consume, AnalysisIncomplete);
      return Result ? remember(std::move(Result)) : ResolverValue{};
    }
    if (Node->K == ResolverValueExpr::Kind::Slice && Node->Input) {
      const uint32_t CombinedOffset =
          uint32_t(Node->SliceOffset) + CurrentOffset;
      if (CombinedOffset > std::numeric_limits<uint16_t>::max())
        return incomplete();
      ResolverValue Result = Self(
          Self, Node->Input, static_cast<uint16_t>(CombinedOffset), Depth + 1);
      return Result ? remember(std::move(Result)) : ResolverValue{};
    }
    if (!consume(4))
      return {};
    auto E = std::make_shared<ResolverValueExpr>();
    E->K = ResolverValueExpr::Kind::Slice;
    E->Size = Size;
    E->SliceOffset = CurrentOffset;
    E->includePropertiesOf(Node);
    E->Input = Node;
    return remember(std::move(E));
  };
  return Slice(Slice, Input, Offset, 0);
}

/// Recognize the direct unsigned-remainder form without creating any theorem
/// nodes in Ctx.  The normalized output is retained for the complete
/// structural matcher below; merge-arm finite-set proofs use only the boolean
/// result so one arm cannot seed another arm's proof context.
static bool provesDirectUnsignedModuloRecipe(
    symbolic::SymContext &Ctx, symbolic::SymRef Index, uint64_t Divisor,
    const std::function<bool(size_t)> &ConsumeWork = {},
    bool *AnalysisIncomplete = nullptr,
    symbolic::SymRef *NormalizedRemainder = nullptr,
    uint32_t *NormalizedWidth = nullptr) {
  using symbolic::SymOp;
  using symbolic::SymRef;

  if (NormalizedRemainder)
    *NormalizedRemainder = {};
  if (NormalizedWidth)
    *NormalizedWidth = 0;
  auto consume = [&](size_t Amount = 1) {
    if (!ConsumeWork || ConsumeWork(Amount))
      return true;
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return false;
  };
  if (!Index || Divisor < limits::kMinJumpTableEntries)
    return false;

  SymRef Remainder = Index;
  for (;;) {
    if (!consume())
      return false;
    const SymOp Extension = Ctx.op(Remainder);
    if (Extension != SymOp::ZExt && Extension != SymOp::SExt)
      break;
    if (Ctx.numOperands(Remainder) != 1)
      return false;
    const SymRef Narrow = Ctx.operand(Remainder, 0);
    const uint32_t NarrowWidth = Ctx.width(Narrow);
    // A sign extension also preserves an exact unsigned remainder when the
    // divisor keeps every possible remainder below the source sign bit.
    // Outside that theorem, retain the historical rejection: arbitrary sign
    // extension does not establish an unsigned table domain.
    if (Extension == SymOp::SExt &&
        (NarrowWidth < 2 || NarrowWidth > 64 ||
         Divisor > (uint64_t{1} << (NarrowWidth - 1))))
      return false;
    Remainder = Narrow;
  }
  // A low-lane extraction retains an unsigned remainder when the complete
  // range fits the selected lane. This includes x86's double-width DIV result.
  if (Ctx.op(Remainder) == SymOp::Extract && Ctx.numOperands(Remainder) == 1 &&
      Ctx.node(Remainder).Aux == 0 && Ctx.width(Remainder) <= 64 &&
      (Ctx.width(Remainder) == 64 ||
       Divisor <= (uint64_t{1} << Ctx.width(Remainder)))) {
    const auto Wide = Ctx.operand(Remainder, 0);
    if (Ctx.op(Wide) == SymOp::URem && Ctx.width(Wide) <= 128)
      Remainder = Wide;
  }
  const uint32_t Width = Ctx.width(Remainder);
  if (Width < 2 || Width > 128)
    return false;
  if (Width < 64 && Divisor >= (uint64_t{1} << Width))
    return false;
  // Wider words are admitted only by the direct remainder theorem. Keep
  // reciprocal matching and its ring arithmetic on the original word domain.
  if (Width <= 64) {
    if (NormalizedRemainder)
      *NormalizedRemainder = Remainder;
    if (NormalizedWidth)
      *NormalizedWidth = Width;
  }

  if (Ctx.op(Remainder) != SymOp::URem || Ctx.numOperands(Remainder) != 2)
    return false;
  const SymRef CandidateDivisor = Ctx.operand(Remainder, 1);
  const std::optional<llvm::APInt> ExactDivisor = Ctx.asConst(CandidateDivisor);
  return ExactDivisor && ExactDivisor->getBitWidth() == Width &&
         ExactDivisor->getActiveBits() <= 64 &&
         ExactDivisor->getZExtValue() == Divisor;
}

/// Prove the complete unsigned remainder recipe emitted for division by a
/// constant.  This is deliberately a structural theorem over the expression
/// produced by the point-sensitive resolver, not a lexical recognition of a
/// multiply and shift: direct URem, explicit UDiv, and LLVM's reciprocal
/// quotient lowering each require the exact scalar N, while the latter two
/// require the same dividend expression in the quotient and `x - q*N`.
/// Consequently a sibling quotient, a predicated reaching definition, or one
/// wrong magic/shift bit cannot authorize a table domain.
static bool provesExactUnsignedModuloRecipe(
    symbolic::SymContext &Ctx, symbolic::SymRef Index, uint64_t Divisor,
    const std::function<bool(size_t)> &ConsumeWork = {},
    bool *AnalysisIncomplete = nullptr,
    std::optional<size_t> ExpressionNodeCountOverride = std::nullopt) {
  using symbolic::SymOp;
  using symbolic::SymRef;

  auto consume = [&](size_t Amount = 1) {
    if (!ConsumeWork || ConsumeWork(Amount))
      return true;
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return false;
  };

  if (!Index || Divisor < limits::kMinJumpTableEntries)
    return false;

  // Table selectors are commonly widened to the internal address container
  // after the machine-width remainder.  Zero extension always preserves the
  // unsigned theorem; the shared direct inspector admits sign extension only
  // when the divisor proves that the source sign bit is always clear.
  SymRef Remainder;
  uint32_t Width = 0;
  if (provesDirectUnsignedModuloRecipe(Ctx, Index, Divisor, ConsumeWork,
                                       AnalysisIncomplete, &Remainder, &Width))
    return true;
  if (!Remainder)
    return false;

  // Builders below intern comparison forms into the same context.  Restrict
  // structural searches to nodes that came from the resolved selector so a
  // failed candidate cannot seed a later proof with theorem-created nodes.
  const size_t ExpressionNodeCount =
      ExpressionNodeCountOverride.value_or(Ctx.numNodes());
  if (ExpressionNodeCount > Ctx.numNodes() ||
      ExpressionNodeCount > std::numeric_limits<uint32_t>::max()) {
    if (AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return false;
  }

  // A modulo identity can only use a dividend that is a dependency of this
  // selector.  Build that immutable dependency envelope before any theorem
  // builders intern comparison nodes.  In a predecessor merge, the frozen
  // context prefix contains every sibling arm; scanning all of it for every
  // arm both wastes quadratic work and lets unrelated siblings enter the
  // candidate inventory.  Canonical SymRefs ensure that any structurally
  // equal dividend used by the selector has the same node identity and is in
  // this closure.
  if (ExpressionNodeCount > (std::numeric_limits<size_t>::max() - 4) / 5)
    return consume(std::numeric_limits<size_t>::max());
  if (!consume(ExpressionNodeCount * 5 + 4))
    return false;
  std::vector<uint8_t> SelectorDependencies(ExpressionNodeCount, 0);
  std::vector<SymRef> DependencyWorklist;
  DependencyWorklist.reserve(ExpressionNodeCount);
  auto enqueueDependency = [&](SymRef Value) {
    if (!Value || Value.index() >= ExpressionNodeCount) {
      if (AnalysisIncomplete)
        *AnalysisIncomplete = true;
      return false;
    }
    if (SelectorDependencies[Value.index()])
      return true;
    if (!consume())
      return false;
    SelectorDependencies[Value.index()] = 1;
    DependencyWorklist.push_back(Value);
    return true;
  };
  // The direct inspector above has already proved that stripping the accepted
  // zero/sign-extension envelope preserves this unsigned remainder.  Seed the
  // structural dependency closure from that normalized remainder: uniform
  // merge extensions may be hoisted while symbolizing the frozen selector,
  // so an arm-local replay can materialize only the equivalent outer wrapper
  // after the frozen prefix.  Its normalized remainder and every dividend it
  // may authorize must still belong to the original selector graph.
  if (!enqueueDependency(Remainder))
    return false;
  for (size_t I = 0; I < DependencyWorklist.size(); ++I) {
    if (!consume())
      return false;
    const llvm::ArrayRef<SymRef> Inputs = Ctx.operands(DependencyWorklist[I]);
    if (!consume(Inputs.size()))
      return false;
    for (SymRef Input : Inputs)
      if (!enqueueDependency(Input))
        return false;
  }

  // Canonical subtraction is Add(dividend, -quotient*divisor).  Try those
  // top-level additive terms before the remaining dependency closure: real
  // compiler recipes then reach their dividend without constructing a full
  // reciprocal theorem for unrelated roots that merely precede it in the
  // context arena.  Keep every other dependency as a bounded fallback for a
  // dividend that was itself flattened into several additive terms.
  if (ExpressionNodeCount > (std::numeric_limits<size_t>::max() - 2) / 2)
    return consume(std::numeric_limits<size_t>::max());
  if (!consume(ExpressionNodeCount * 2 + 2))
    return false;
  std::vector<SymRef> DividendCandidates;
  DividendCandidates.reserve(ExpressionNodeCount);
  auto appendDividendCandidate = [&](SymRef Candidate) {
    if (!Candidate || Candidate.index() >= ExpressionNodeCount) {
      if (AnalysisIncomplete)
        *AnalysisIncomplete = true;
      return false;
    }
    uint8_t &State = SelectorDependencies[Candidate.index()];
    if (State != 1)
      return true;
    State = 2;
    if (Ctx.width(Candidate) != Width || Ctx.isConst(Candidate))
      return true;
    if (!consume())
      return false;
    DividendCandidates.push_back(Candidate);
    return true;
  };
  const llvm::ArrayRef<SymRef> RemainderTerms = Ctx.operands(Remainder);
  if (!consume(RemainderTerms.size()))
    return false;
  // Even divisors admit the factored reciprocal recipes below. Defer their
  // products so a negative back-multiply cannot seed an expensive nested
  // reciprocal search before the flattened Add dividend is tried. Preserve
  // the established order for odd divisors; all products remain fallbacks.
  for (SymRef Term : RemainderTerms)
    if ((Divisor % 2 != 0 || Ctx.op(Term) != SymOp::Mul) &&
        !appendDividendCandidate(Term))
      return false;
  // Flattened back-subtracts can retain the original dividend as a sibling
  // Add node rather than as one of the remainder's direct terms.  Prefer all
  // selector-local Add dependencies before generic variables/products; this
  // changes proof search order only and preserves the same frozen dependency
  // envelope and theorem checks.
  if (!consume(ExpressionNodeCount))
    return false;
  for (size_t NodeIndex = 0; NodeIndex < ExpressionNodeCount; ++NodeIndex) {
    SymRef Candidate(static_cast<uint32_t>(NodeIndex));
    if (SelectorDependencies[NodeIndex] == 1 &&
        Ctx.op(Candidate) == SymOp::Add && !appendDividendCandidate(Candidate))
      return false;
  }
  if (!consume(ExpressionNodeCount))
    return false;
  for (size_t NodeIndex = 0; NodeIndex < ExpressionNodeCount; ++NodeIndex)
    if (!appendDividendCandidate(SymRef(static_cast<uint32_t>(NodeIndex))))
      return false;

  auto consumeSortWork = [&](size_t Count) {
    const size_t Levels =
        Count > 1 ? llvm::Log2_64_Ceil(static_cast<uint64_t>(Count)) : 0;
    const size_t Cost = Levels + 3;
    if (Count != 0 && Cost > std::numeric_limits<size_t>::max() / Count)
      return consume(std::numeric_limits<size_t>::max());
    return consume(Count * Cost);
  };
  // mkAdd/mkMul flatten nested n-ary nodes, build ordered coefficient sets,
  // and sort retained operands.  Count the same appearance tree before calling
  // a canonical builder; a depth overflow is incomplete evidence, never
  // permission for hidden unbounded work.
  std::function<bool(SymRef, SymOp, unsigned, size_t &)>
      consumeCanonicalOperand =
          [&](SymRef Value, SymOp Builder, unsigned Depth, size_t &Leaves) {
            if (!Value || Depth > limits::kMaxJumpTableGuardExpressionDepth) {
              if (AnalysisIncomplete)
                *AnalysisIncomplete = true;
              return false;
            }
            if (!consume())
              return false;
            if (Ctx.op(Value) == Builder) {
              const llvm::ArrayRef<SymRef> Children = Ctx.operands(Value);
              if (!consume(Children.size()))
                return false;
              for (SymRef Child : Children)
                if (!consumeCanonicalOperand(Child, Builder, Depth + 1, Leaves))
                  return false;
              return true;
            }
            if (Leaves == std::numeric_limits<size_t>::max())
              return consume(std::numeric_limits<size_t>::max());
            ++Leaves;
            // Addition's coefficient splitter rebuilds the non-constant tail of
            // a product with three or more factors.  Prepay that nested mul's
            // walk and sort as part of the same builder transaction.
            if (Builder == SymOp::Add && Ctx.op(Value) == SymOp::Mul &&
                Ctx.numOperands(Value) >= 3) {
              const size_t Tail = Ctx.numOperands(Value) - 1;
              if (!consume(Tail) || !consumeSortWork(Tail))
                return false;
            }
            return true;
          };
  auto consumeCanonicalBuilder = [&](SymOp Builder,
                                     llvm::ArrayRef<SymRef> Inputs) {
    size_t Leaves = 0;
    if (!consume(Inputs.size()))
      return false;
    for (SymRef Input : Inputs)
      if (!consumeCanonicalOperand(Input, Builder, 0, Leaves))
        return false;
    return consumeSortWork(Leaves);
  };
  auto mkAddBudgeted = [&](llvm::ArrayRef<SymRef> Inputs) -> SymRef {
    return consumeCanonicalBuilder(SymOp::Add, Inputs) ? Ctx.mkAdd(Inputs)
                                                       : SymRef{};
  };
  auto mkMulBudgeted = [&](llvm::ArrayRef<SymRef> Inputs) -> SymRef {
    return consumeCanonicalBuilder(SymOp::Mul, Inputs) ? Ctx.mkMul(Inputs)
                                                       : SymRef{};
  };
  auto mkAdd2Budgeted = [&](SymRef A, SymRef B) -> SymRef {
    const SymRef Inputs[] = {A, B};
    return mkAddBudgeted(Inputs);
  };
  auto mkMul2Budgeted = [&](SymRef A, SymRef B) -> SymRef {
    const SymRef Inputs[] = {A, B};
    return mkMulBudgeted(Inputs);
  };
  auto mkSubBudgeted = [&](SymRef A, SymRef B) -> SymRef {
    const SymRef AddInputs[] = {A, B};
    const SymRef MulInputs[] = {B};
    if (!consumeCanonicalBuilder(SymOp::Mul, MulInputs) ||
        !consumeCanonicalBuilder(SymOp::Add, AddInputs))
      return {};
    return Ctx.mkSub(A, B);
  };
  auto consumeExtractBuilder = [&](SymRef Value) {
    // mkExtract can recursively collapse Extract/ZExt chains and, for a
    // Concat, walk every part before rebuilding the kept slice.  Every concat
    // operand has positive width, so ValueWidth bounds the fan-out; arena size
    // bounds every recursive chain.  Prepay their product (plus the rebuild
    // pass) before entering the canonical builder.
    const size_t ArenaNodes = Ctx.numNodes();
    const size_t ValueWidth = Ctx.width(Value);
    const size_t Max = std::numeric_limits<size_t>::max();
    if (ArenaNodes != 0 && ValueWidth > Max / ArenaNodes)
      return consume(Max);
    const size_t RecursiveWork = ArenaNodes * ValueWidth;
    if (RecursiveWork > Max - ValueWidth)
      return consume(Max);
    return consume(RecursiveWork + ValueWidth);
  };
  auto shiftRight = [&](SymRef Value, uint32_t Amount) -> SymRef {
    if (Amount == 0)
      return Value;
    if (!consume(2))
      return {};
    return Ctx.mkLShr(Value, Ctx.mkConst(Ctx.width(Value), Amount));
  };
  auto ensureAppendCapacity = [&](auto &Values, size_t Additional = 1) {
    if (Additional > std::numeric_limits<size_t>::max() - Values.size()) {
      consume(std::numeric_limits<size_t>::max());
      return false;
    }
    const size_t Required = Values.size() + Additional;
    if (Required <= Values.capacity())
      return true;
    size_t NewCapacity = Values.capacity() == 0 ? 1 : Values.capacity();
    while (NewCapacity < Required) {
      if (NewCapacity > std::numeric_limits<size_t>::max() / 2) {
        NewCapacity = Required;
        break;
      }
      NewCapacity *= 2;
    }
    if (NewCapacity < Required ||
        NewCapacity >
            (std::numeric_limits<size_t>::max() - Values.size()) / 2) {
      consume(std::numeric_limits<size_t>::max());
      return false;
    }
    if (!consume(NewCapacity * 2 + Values.size()))
      return false;
    Values.reserve(NewCapacity);
    return true;
  };
  auto addUnique = [&](std::vector<SymRef> &Values, SymRef Value) {
    if (!Value)
      return true;
    if (!consume(Values.size()))
      return false;
    if (std::find(Values.begin(), Values.end(), Value) == Values.end()) {
      if (!ensureAppendCapacity(Values) || !consume())
        return false;
      Values.push_back(Value);
    }
    return true;
  };

  // AArch64 and other -O0 paths can preserve the exact machine identity
  //
  //   x - (x /u N) * N.
  //
  // Search only UDiv factors of the selector's top-level subtraction term,
  // rebuild that one identity with the context's canonical arithmetic, and
  // require node equality with the selector.  This keeps reciprocal recipes
  // on their established budget path while admitting commuted multiplication
  // and rejecting SDiv/SRem, a foreign dividend, or either scalar differing
  // from N; it is not a generic range or algebraic-equivalence fallback.
  auto matchesExplicitUnsignedDivision = [&](SymRef Quotient) {
    if (Ctx.op(Quotient) != SymOp::UDiv || Ctx.width(Quotient) != Width ||
        Ctx.numOperands(Quotient) != 2)
      return false;
    const SymRef Dividend = Ctx.operand(Quotient, 0);
    const SymRef CandidateDivisor = Ctx.operand(Quotient, 1);
    const std::optional<llvm::APInt> ExactDivisor =
        Ctx.asConst(CandidateDivisor);
    if (!ExactDivisor || Ctx.width(Dividend) != Width ||
        ExactDivisor->getBitWidth() != Width ||
        ExactDivisor->getActiveBits() > 64 ||
        ExactDivisor->getZExtValue() != Divisor)
      return false;
    const SymRef Product = mkMul2Budgeted(Quotient, CandidateDivisor);
    const SymRef Expected =
        Product ? mkSubBudgeted(Dividend, Product) : SymRef{};
    if (!Expected)
      return false;
    return Expected == Remainder;
  };
  std::vector<SymRef> ExplicitQuotients;
  if (!consume(2))
    return false;
  if (Ctx.op(Remainder) == SymOp::Add) {
    const llvm::ArrayRef<SymRef> Terms = Ctx.operands(Remainder);
    if (!consume(Terms.size()))
      return false;
    for (SymRef Term : Terms) {
      if (!consume())
        return false;
      if (Ctx.op(Term) != SymOp::Mul)
        continue;
      const llvm::ArrayRef<SymRef> Factors = Ctx.operands(Term);
      if (!consume(Factors.size()))
        return false;
      for (SymRef Factor : Factors) {
        if (!consume())
          return false;
        if (Ctx.op(Factor) == SymOp::UDiv) {
          if (!ensureAppendCapacity(ExplicitQuotients) || !consume())
            return false;
          ExplicitQuotients.push_back(Factor);
        }
      }
    }
  }
  // operands() borrows the context's shared operand pool.  Compare only after
  // every candidate ref has been copied: the canonical builders may intern new
  // nodes and reallocate that pool when a candidate is a completed negative.
  for (SymRef Quotient : ExplicitQuotients) {
    if (!consume())
      return false;
    if (matchesExplicitUnsignedDivision(Quotient))
      return true;
  }

  if (Width > 32) {
    // The two exact machine identities above need no widened reciprocal
    // construction and therefore remain valid for a 64-bit selector.  The
    // compiler-reciprocal theorem below uses a bounded 2W-bit full product and
    // is deliberately limited to widths whose double fits this symbolizer's
    // 64-bit bit-vector envelope.
    return false;
  }

  const uint32_t WideWidth = Width * 2;

  struct QuotientForm {
    SymRef Narrow;
    SymRef Wide;
  };
  auto addQuotient = [&](std::vector<QuotientForm> &Forms, SymRef Narrow,
                         SymRef Wide) {
    if (!Narrow || !Wide || Ctx.width(Narrow) != Width ||
        Ctx.width(Wide) != WideWidth)
      return true;
    if (!consume(Forms.size()))
      return false;
    if (std::none_of(Forms.begin(), Forms.end(), [&](const QuotientForm &F) {
          return F.Narrow == Narrow && F.Wide == Wide;
        })) {
      if (!ensureAppendCapacity(Forms) || !consume())
        return false;
      Forms.push_back({Narrow, Wide});
    }
    return true;
  };

  // Low-bit extraction is a ring homomorphism for addition and
  // multiplication.  Backends may therefore spell q*N in a wider address
  // container (including factored LEAs) before taking the low machine word,
  // while the theorem below constructs the equivalent W-bit product.  Reduce
  // only those exact ring operations through low extracts/zexts; every other
  // wide expression stays an opaque, exact low-extract leaf.  This is a
  // structural normalization, not a numeric range approximation.
  // SymRef is a stable arena index.  Index the memo directly instead of using
  // an ordered map whose hidden logarithmic find/emplace work would escape the
  // exact-recipe account.  Resize is prepaid before allocation; nodes interned
  // by normalization are incorporated lazily on their first visit.
  std::vector<SymRef> LowRingMemo;
  if (!consume(2))
    return false;
  std::function<SymRef(SymRef, unsigned)> normalizeLowRing =
      [&](SymRef Value, unsigned Depth) -> SymRef {
    if (!Value || Depth > limits::kMaxJumpTableGuardExpressionDepth) {
      if (AnalysisIncomplete)
        *AnalysisIncomplete = true;
      return {};
    }
    if (!consume())
      return {};
    if (Value.index() >= LowRingMemo.size()) {
      const size_t NodeCount = Ctx.numNodes();
      if (Value.index() >= NodeCount)
        return {};
      const size_t AddedNodes = NodeCount - LowRingMemo.size();
      if (!ensureAppendCapacity(LowRingMemo, AddedNodes) ||
          !consume(AddedNodes))
        return {};
      LowRingMemo.resize(NodeCount);
    }
    if (LowRingMemo[Value.index()])
      return LowRingMemo[Value.index()];

    const uint32_t ValueWidth = Ctx.width(Value);
    if (ValueWidth < Width)
      return {};
    SymRef Result;
    const SymOp Op = Ctx.op(Value);
    if (Ctx.isConst(Value)) {
      if (!consume())
        return {};
      Result = Ctx.mkConst(Ctx.constValue(Value).zextOrTrunc(Width));
    } else if ((Op == SymOp::ZExt || Op == SymOp::SExt) &&
               Ctx.numOperands(Value) == 1 &&
               Ctx.width(Ctx.operand(Value, 0)) == Width) {
      Result = Ctx.operand(Value, 0);
    } else if (Op == SymOp::Shl && ValueWidth == Width &&
               Ctx.numOperands(Value) == 2) {
      // A width-preserving constant left shift is multiplication by an exact
      // power of two in the same modulo-2^W ring.  Backends routinely use this
      // spelling inside factored q*N back-multiplies (for example
      // `(q << 2) * 3` for q*12).  Normalize only an in-range scalar constant;
      // a variable, oversized, or differently sized shift remains opaque and
      // therefore cannot authenticate a modulo domain.
      const SymRef Input = Ctx.operand(Value, 0);
      const SymRef Amount = Ctx.operand(Value, 1);
      const std::optional<llvm::APInt> Shift = Ctx.asConst(Amount);
      if (!Shift || Shift->getActiveBits() > 64 ||
          Shift->getZExtValue() >= Width)
        return {};
      SymRef Low = normalizeLowRing(Input, Depth + 1);
      if (!Low || !consume(2))
        return {};
      const llvm::APInt Factor = llvm::APInt::getOneBitSet(
          Width, static_cast<unsigned>(Shift->getZExtValue()));
      Result = mkMul2Budgeted(Low, Ctx.mkConst(Factor));
    } else if ((Op == SymOp::Add || Op == SymOp::Mul) && ValueWidth >= Width) {
      const size_t OperandCount = Ctx.numOperands(Value);
      if (OperandCount == 0 || !consume(OperandCount))
        return {};
      std::vector<SymRef> Reduced;
      if (!consume(2) || !ensureAppendCapacity(Reduced, OperandCount))
        return {};
      for (size_t OperandIndex = 0; OperandIndex < OperandCount;
           ++OperandIndex) {
        const SymRef Operand = Ctx.operand(Value, OperandIndex);
        SymRef Low = normalizeLowRing(Operand, Depth + 1);
        if (!Low || !consume())
          return {};
        Reduced.push_back(Low);
      }
      if (!consume())
        return {};
      Result =
          Op == SymOp::Add ? mkAddBudgeted(Reduced) : mkMulBudgeted(Reduced);
    } else if (Op == SymOp::Extract && Ctx.numOperands(Value) == 1 &&
               Ctx.node(Value).Aux == 0 && ValueWidth == Width) {
      Result = normalizeLowRing(Ctx.operand(Value, 0), Depth + 1);
    } else if (ValueWidth == Width) {
      Result = Value;
    } else {
      if (!consumeExtractBuilder(Value))
        return {};
      Result = Ctx.mkExtract(Value, 0, Width);
    }
    if (!Result || !consume())
      return {};
    LowRingMemo[Value.index()] = Result;
    return Result;
  };

  struct DividendRecipe {
    SymRef RemainderDividend;
    SymRef QuotientDividend;
    uint64_t QuotientDivisor = 0;
    unsigned LeadingZeros = 0;
  };
  if (DividendCandidates.size() > (std::numeric_limits<size_t>::max() - 2) / 6)
    return consume(std::numeric_limits<size_t>::max());
  if (!consume(DividendCandidates.size() * 6 + 2))
    return false;
  std::vector<DividendRecipe> DividendRecipes;
  DividendRecipes.reserve(DividendCandidates.size() * 3);
  auto appendDividendRecipe = [&](DividendRecipe Recipe) {
    if (!consume())
      return false;
    DividendRecipes.push_back(Recipe);
    return true;
  };
  for (SymRef Dividend : DividendCandidates) {
    if (!consume())
      return false;
    // `(x >> K) / N == x / (N << K)` for unsigned integers.  ARM and other
    // backends may fuse the source shift into the reciprocal quotient while
    // retaining `(x >> K) - q*N` as the remainder.  Authenticate that exact
    // theorem before the ordinary unfused recipe; neither a signed shift nor
    // an overflowing effective divisor receives this alternative.
    if (Ctx.op(Dividend) == SymOp::LShr && Ctx.numOperands(Dividend) == 2) {
      if (!consume(3))
        return false;
      const SymRef Base = Ctx.operand(Dividend, 0);
      const std::optional<llvm::APInt> Shift =
          Ctx.asConst(Ctx.operand(Dividend, 1));
      if (Shift && Shift->getActiveBits() <= 64) {
        const uint64_t Amount = Shift->getZExtValue();
        if (Amount > 0 && Amount < Width &&
            Divisor <= (std::numeric_limits<uint64_t>::max() >> Amount)) {
          const uint64_t EffectiveDivisor = Divisor << Amount;
          // LLVM's reciprocal selector can use the zeros introduced by the
          // logical shift without spelling an explicit pre-shift in the
          // quotient.  Rebuild that exact recipe first.
          if (!appendDividendRecipe(
                  {Dividend, Dividend, Divisor, static_cast<unsigned>(Amount)}))
            return false;
          if ((Width == 64 || EffectiveDivisor < (uint64_t{1} << Width)) &&
              !appendDividendRecipe({Dividend, Base, EffectiveDivisor, 0}))
            return false;
        }
      }
    }
    if (!appendDividendRecipe({Dividend, Dividend, Divisor, 0}))
      return false;
  }

  // Clang can divide a zero-extended 32-bit value by N with the high half of
  // a 64 x 64 multiply, using a 64-bit reciprocal coarser than the ordinary
  // 32-bit magic recipe.  Authenticate the *observed* constant rather than
  // borrowing a compiler-version-specific magic choice.  For
  //   q = floor(x * M / 2^64), 0 <= x < 2^32,
  // write N*M = 2^64 + E.  E >= 0 and (2^32-1)*E < 2^64 imply that the
  // quotient is exactly floor(x/N), including the largest possible remainder
  // N-1.  Here N < 2^32 and M < 2^64, so both N*M and E*(2^32-1) fit in the
  // 128-bit APInt used below without wraparound.  Rebuild the entire selector
  // with the same dividend and observed reciprocal; a matching constant in
  // an unrelated expression grants nothing.
  auto matchesObservedHighHalf = [&]() -> bool {
    const llvm::APInt Scale = llvm::APInt::getOneBitSet(128, 64);
    const llvm::APInt MaxDividend = llvm::APInt::getLowBitsSet(128, Width);
    for (size_t NodeIndex = 0; NodeIndex < ExpressionNodeCount; ++NodeIndex) {
      if (!consume())
        return false;
      if (!SelectorDependencies[NodeIndex])
        continue;
      const SymRef MagicRef(static_cast<uint32_t>(NodeIndex));
      if (!Ctx.isConst(MagicRef) || Ctx.width(MagicRef) != 128)
        continue;
      const llvm::APInt MagicValue = Ctx.constValue(MagicRef);
      if (MagicValue.isZero() || MagicValue.getActiveBits() > 64)
        continue;
      const llvm::APInt Product = MagicValue * llvm::APInt(128, Divisor);
      if (Product.ult(Scale))
        continue;
      const llvm::APInt Excess = Product - Scale;
      if ((Excess * MaxDividend).uge(Scale))
        continue;

      for (SymRef Dividend : DividendCandidates) {
        if (!consume(4))
          return false;
        const SymRef WideDividend = Ctx.mkZExt(Dividend, 128);
        const SymRef FullProduct =
            WideDividend ? mkMul2Budgeted(WideDividend, MagicRef) : SymRef{};
        if (!FullProduct || !consumeExtractBuilder(FullProduct))
          return false;
        const SymRef Quotient = Ctx.mkExtract(FullProduct, 64, Width);
        const SymRef BackMultiply =
            mkMul2Budgeted(Quotient, Ctx.mkConst(Width, Divisor));
        const SymRef Expected =
            BackMultiply ? mkSubBudgeted(Dividend, BackMultiply) : SymRef{};
        if (!Expected)
          return false;
        if (Expected == Remainder)
          return true;
      }
    }
    return false;
  };

  for (const DividendRecipe &Recipe : DividendRecipes) {
    const SymRef Dividend = Recipe.RemainderDividend;
    if (!consume())
      return false;

    const llvm::APInt D(Width, Recipe.QuotientDivisor,
                        /*isSigned=*/false, /*implicitTrunc=*/true);
    if (D.isZero() || D.isOne())
      continue;
    const llvm::UnsignedDivisionByConstantInfo Magic =
        llvm::UnsignedDivisionByConstantInfo::get(
            D, Recipe.LeadingZeros, /*AllowEvenDivisorOptimization=*/true,
            /*AllowWidenOptimization=*/false);
    if (Magic.Widen || Magic.Magic.getBitWidth() != Width ||
        Magic.PreShift >= Width || Magic.PostShift >= Width)
      continue;

    SymRef DivInput = shiftRight(Recipe.QuotientDividend, Magic.PreShift);
    if (!DivInput || !consume(3))
      return false;
    SymRef WideInput = Ctx.mkZExt(DivInput, WideWidth);
    SymRef WideMagic = Ctx.mkConst(Magic.Magic.zextOrTrunc(WideWidth));
    SymRef FullProduct = mkMul2Budgeted(WideMagic, WideInput);
    if (!FullProduct)
      return false;

    // Backends spell mulhi either as extract(full, W, W), or as a logical
    // shift followed by a low extract.  Keep both exact forms; no algebraic
    // approximation or numeric coincidence is accepted.
    std::vector<SymRef> HighForms;
    if (!consume(2) || !consume())
      return false;
    SymRef DirectHigh = Ctx.mkExtract(FullProduct, Width, Width);
    SymRef ShiftedProduct = shiftRight(FullProduct, Width);
    if (!ShiftedProduct || !consume())
      return false;
    SymRef ShiftedHigh = Ctx.mkExtract(ShiftedProduct, 0, Width);
    if (!addUnique(HighForms, DirectHigh) || !addUnique(HighForms, ShiftedHigh))
      return false;

    std::vector<QuotientForm> Quotients;
    if (!consume(2))
      return false;
    if (!Magic.IsAdd) {
      for (SymRef High : HighForms) {
        SymRef Narrow = shiftRight(High, Magic.PostShift);
        if (!Narrow || !consume())
          return false;
        if (!addQuotient(Quotients, Narrow, Ctx.mkZExt(Narrow, WideWidth)))
          return false;
      }
      // x86 commonly performs the post-shift directly on the full widened
      // product and keeps that W-bit quotient in a wide register until the
      // low-width back-multiply.
      SymRef Wide = shiftRight(FullProduct, Width + Magic.PostShift);
      if (!Wide || !consume())
        return false;
      if (!addQuotient(Quotients, Ctx.mkExtract(Wide, 0, Width), Wide))
        return false;
    } else {
      if (Magic.PreShift != 0)
        continue; // LLVM's IsAdd recipe and pre-shift are mutually exclusive.
      for (SymRef High : HighForms) {
        if (!consume())
          return false;
        SymRef Difference = mkSubBudgeted(DivInput, High);
        SymRef HalfDifference =
            Difference ? shiftRight(Difference, 1) : SymRef{};
        if (!HalfDifference || !consume())
          return false;
        SymRef Adjusted = mkAdd2Budgeted(High, HalfDifference);
        if (!Adjusted)
          return false;
        SymRef Narrow = shiftRight(Adjusted, Magic.PostShift);
        if (!Narrow || !consume())
          return false;
        if (!addQuotient(Quotients, Narrow, Ctx.mkZExt(Narrow, WideWidth)))
          return false;
      }
    }

    auto lowWideProduct = [&](uint64_t Factor, SymRef WideQuotient) -> SymRef {
      if (!consume(3))
        return {};
      SymRef Product =
          mkMul2Budgeted(Ctx.mkConst(WideWidth, Factor), WideQuotient);
      if (!Product)
        return {};
      return Ctx.mkExtract(Product, 0, Width);
    };
    // clang/LLVM x86 lowers uncooperative 32-bit unsigned division with
    // AllowWidenOptimization: MULHU of zext64(x) by a 64-bit magic
    // ((2^W+Magic)<<k) and no post-shift.  The 128-bit product does not fit
    // the 2W-bit non-widen theorem above.  Charge only the interned zext/mul/
    // extract nodes; mkExtract of a mul of two zexts does not walk a concat.
    if (Width == 32 && Ctx.width(Recipe.QuotientDividend) == Width) {
      const llvm::UnsignedDivisionByConstantInfo WideMagics =
          llvm::UnsignedDivisionByConstantInfo::get(
              D, Recipe.LeadingZeros,
              /*AllowEvenDivisorOptimization=*/true,
              /*AllowWidenOptimization=*/true);
      if (WideMagics.Widen && !WideMagics.IsAdd && WideMagics.PreShift == 0 &&
          WideMagics.PostShift == 0 && WideMagics.Magic.getBitWidth() == 64) {
        if (!consume(12))
          return false;
        SymRef X64 = Ctx.mkZExt(Recipe.QuotientDividend, 64);
        SymRef X128 = X64 ? Ctx.mkZExt(X64, 128) : SymRef{};
        SymRef Magic64 = Ctx.mkConst(WideMagics.Magic);
        SymRef Magic128 = Magic64 ? Ctx.mkZExt(Magic64, 128) : SymRef{};
        SymRef Prod =
            (X128 && Magic128) ? mkMul2Budgeted(X128, Magic128) : SymRef{};
        if (Prod) {
          SymRef Q64 = Ctx.mkExtract(Prod, 64, 64);
          SymRef Q32 = Q64 ? Ctx.mkExtract(Q64, 0, 32) : SymRef{};
          if (Q32 && !addQuotient(Quotients, Q32, Q64))
            return false;
        } else if (AnalysisIncomplete && *AnalysisIncomplete) {
          return false;
        }
      }
    }

    auto matchesRemainder = [&](const QuotientForm &Q) {
      if (!consume(3))
        return false;
      SymRef NarrowProduct =
          mkMul2Budgeted(Ctx.mkConst(Width, Divisor), Q.Narrow);
      SymRef NarrowRemainder =
          NarrowProduct ? mkSubBudgeted(Dividend, NarrowProduct) : SymRef{};
      SymRef WideProduct = lowWideProduct(Divisor, Q.Wide);
      if (!NarrowRemainder || !WideProduct || !consume())
        return false;
      SymRef WideRemainder = mkSubBudgeted(Dividend, WideProduct);
      if (!WideRemainder)
        return false;
      if (NarrowRemainder == Remainder || WideRemainder == Remainder)
        return true;

      SymRef NormalizedActual = normalizeLowRing(Remainder, 0);
      SymRef NormalizedNarrow = normalizeLowRing(NarrowRemainder, 0);
      SymRef NormalizedWide = normalizeLowRing(WideRemainder, 0);
      if (!NormalizedActual || !NormalizedNarrow || !NormalizedWide)
        return false;
      if (NormalizedActual == NormalizedNarrow ||
          NormalizedActual == NormalizedWide)
        return true;

      // LEA often realizes q*(2^k-1) as q*2^k-q in the widened address
      // container.  Match that exact identity rather than treating an
      // arbitrary linear tree as a modulus.
      const uint64_t Above = llvm::PowerOf2Ceil(Divisor);
      if (Above > Divisor && Above - Divisor == 1) {
        SymRef Product = lowWideProduct(Above, Q.Wide);
        if (!Product || !consume(2))
          return false;
        SymRef Sum = mkAdd2Budgeted(Dividend, Q.Narrow);
        SymRef Expected = Sum ? mkSubBudgeted(Sum, Product) : SymRef{};
        if (Expected == Remainder)
          return true;
      }
      if (Divisor > 1 && llvm::isPowerOf2_64(Divisor - 1)) {
        const uint64_t Below = Divisor - 1;
        SymRef Product = lowWideProduct(Below, Q.Wide);
        if (!Product || !consume(2))
          return false;
        SymRef Sum = mkAdd2Budgeted(Q.Narrow, Product);
        SymRef Expected = Sum ? mkSubBudgeted(Dividend, Sum) : SymRef{};
        if (Expected == Remainder)
          return true;
      }
      return false;
    };
    if (std::any_of(Quotients.begin(), Quotients.end(), matchesRemainder))
      return true;
    // A backend can factor 2^k out of the back-multiply by retaining that
    // scale in the quotient: ((high >> (s-k)) & ~((1<<k)-1)) ==
    // (high >> s) * 2^k. Match only this exact unsigned identity, using the
    // same LLVM reciprocal and requiring 2^k to divide the original divisor.
    if (!Magic.IsAdd) {
      const unsigned FactoredBits =
          std::min<unsigned>(llvm::countr_zero(Divisor), Magic.PostShift);
      for (unsigned Bits = 1; Bits <= FactoredBits; ++Bits)
        for (SymRef High : HighForms) {
          SymRef Shifted = shiftRight(High, Magic.PostShift - Bits);
          // HighForms contain only Extract/Const nodes; the optional LShr
          // cannot introduce an AND tree that would need a recursive charge.
          if (!Shifted || !consume(8) || !consumeSortWork(2))
            return false;
          SymRef Mask =
              Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Width - Bits));
          SymRef ScaledQuotient = Ctx.mkAnd(Shifted, Mask);
          SymRef Product = mkMul2Budgeted(ScaledQuotient,
                                          Ctx.mkConst(Width, Divisor >> Bits));
          SymRef Expected =
              Product ? mkSubBudgeted(Dividend, Product) : SymRef{};
          if (!Expected)
            return false;
          SymRef ActualRing = normalizeLowRing(Remainder, 0);
          SymRef ExpectedRing = normalizeLowRing(Expected, 0);
          if (ActualRing && ActualRing == ExpectedRing)
            return true;
        }
    }
  }
  return Width == 32 && matchesObservedHighHalf();
}

// The source of truth for the predicate forms used by edge refinement. Local
// shape inspection may avoid reconstructing operands only when this policy
// cannot use their producer, and its exact, unguarded shape is known.
static bool resolverPredicateCanFilter(NdOp Opcode,
                                       ResolverPredicateMode Mode) {
  if (Mode == ResolverPredicateMode::Unconstrained)
    return false;
  switch (Opcode) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
    return true;
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
    return Mode != ResolverPredicateMode::Equality;
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::INT_CARRY:
    return Mode == ResolverPredicateMode::Joined;
  default:
    return false;
  }
}

enum class ResolverResultKind : uint8_t { Invalid, Cycle, Value };
struct ResolverResult {
  ResolverResultKind Kind = ResolverResultKind::Invalid;
  ResolverValue Value;
  // Lane whose in-progress value query produced this cycle.  A full-width
  // copy carries the token into another register without retagging it.  Empty
  // for a legacy untagged cycle and for every memory cycle.
  bool HasCycleLane = false;
  VnodeSpace CycleSpace = VnodeSpace::CONST;
  uint64_t CycleOffset = 0;
  uint16_t CycleSize = 0;
};

static bool sameCycleLane(const ResolverResult &Cycle, const NdVar &Lane) {
  return Cycle.HasCycleLane && Cycle.CycleSpace == Lane.Space &&
         Cycle.CycleOffset == Lane.Offset && Cycle.CycleSize == Lane.Size;
}

static ResolverResult resolverInvalid() { return {}; }
static ResolverResult resolverCycle(const NdVar *Lane = nullptr) {
  ResolverResult Result;
  Result.Kind = ResolverResultKind::Cycle;
  if (Lane && Lane->Size != 0 && (Lane->isReg() || Lane->isTemp())) {
    Result.HasCycleLane = true;
    Result.CycleSpace = Lane->Space;
    Result.CycleOffset = Lane->Offset;
    Result.CycleSize = Lane->Size;
  }
  return Result;
}
static ResolverResult resolverValue(ResolverValue Value) {
  return Value ? ResolverResult{ResolverResultKind::Value, std::move(Value)}
               : resolverInvalid();
}

template <typename ConsumeWorkFn>
static ResolverResult
mergeResolverResults(llvm::ArrayRef<ResolverResult> Incoming,
                     std::string_view MergeRoot, bool IgnoreTransparentCycles,
                     const size_t *WorkBudget, ConsumeWorkFn &&ConsumeWork,
                     bool *AnalysisIncomplete,
                     bool CompareAddressArithmetic = false,
                     bool RetainIdenticalPredecessorMerge = false) {
  bool WorkExhausted = false;
  auto consume = [&](size_t Amount = 1) {
    const bool Available = ConsumeWork(Amount);
    WorkExhausted |= !Available;
    if (!Available && AnalysisIncomplete)
      *AnalysisIncomplete = true;
    return Available;
  };
  if (Incoming.size() > (std::numeric_limits<size_t>::max() - 2) / 2) {
    consume(std::numeric_limits<size_t>::max());
    return resolverInvalid();
  }
  // Preserve the buffer and value lifetime charges even when the result
  // reuses an incoming value. The caller owns the inputs throughout this
  // call; only a new merge needs its own buffer and retained references.
  if (!consume(Incoming.size() * 2 + 2))
    return resolverInvalid();
  const ResolverValue *FirstValue = nullptr;
  size_t ValueCount = 0;
  bool SawCycle = false;
  bool SawUntaggedCycle = false;
  bool CycleTagConflict = false;
  const ResolverResult *UnanimousCycle = nullptr;
  for (const ResolverResult &R : Incoming) {
    if (!consume())
      return resolverInvalid();
    if (R.Kind == ResolverResultKind::Cycle) {
      SawCycle = true;
      if (!R.HasCycleLane)
        SawUntaggedCycle = true;
      else if (!UnanimousCycle)
        UnanimousCycle = &R;
      else if (UnanimousCycle->CycleSpace != R.CycleSpace ||
               UnanimousCycle->CycleOffset != R.CycleOffset ||
               UnanimousCycle->CycleSize != R.CycleSize)
        CycleTagConflict = true;
      continue;
    }
    if (R.Kind != ResolverResultKind::Value || !R.Value)
      return resolverInvalid();
    if (!consume())
      return resolverInvalid();
    if (!FirstValue)
      FirstValue = &R.Value;
    ++ValueCount;
  }
  if (!FirstValue) {
    // Every arm is a cycle.  A unanimous lane tag is that lane's value.
    // Mixed tags are different values.  An untagged arm keeps the legacy
    // transparent cycle so memory merges and same-register copies do not
    // gain a lane they never had.
    if (CycleTagConflict)
      return resolverInvalid();
    if (SawUntaggedCycle || !UnanimousCycle)
      return resolverCycle();
    return *UnanimousCycle;
  }
  // A raw predecessor cycle is transparent only when the caller reached it
  // without crossing any overlapping definition.  Definitions propagate a
  // cycle as Invalid below, except an exact full-width copy.  The caller
  // keeps a token carried in another register as that saved value and does
  // not pass it here: mixing it with a different arm is a disagreement.
  // This opt-in cannot erase a loop-carried SELECT, arithmetic update, or
  // partial-lane write.
  if (SawCycle && !IgnoreTransparentCycles)
    return resolverInvalid();
  const ResolverValue &Common = *FirstValue;
  // One value only needs its original self-comparison charge; it cannot use
  // the child-comparison cache below.
  if (ValueCount == 1)
    return consume() ? resolverValue(Common) : resolverInvalid();
  struct Comparison {
    const ResolverValueExpr *A = nullptr;
    const ResolverValueExpr *B = nullptr;
    size_t Work = 0;
    unsigned Depth = 0;
  };
  using ComparisonTable = std::array<Comparison, 128>;
  static_assert(sizeof(ComparisonTable) <= 4096);
  std::unique_ptr<ComparisonTable> Comparisons;
  unsigned ComparedPairs = 0;
  auto Same = [&](auto &&Self, const ResolverValue &A, const ResolverValue &B,
                  unsigned Depth) -> bool {
    if (Depth > limits::kMaxJumpTableGuardExpressionDepth) {
      WorkExhausted = true;
      if (AnalysisIncomplete)
        *AnalysisIncomplete = true;
      return false;
    }
    if (!consume())
      return false;
    if (A == B)
      return true;
    if (!A || !B || A->K != B->K || A->Size != B->Size ||
        A->SliceOffset != B->SliceOffset || A->Constant != B->Constant ||
        A->Provenance != B->Provenance ||
        A->AddressOwnerVA != B->AddressOwnerVA)
      return false;
    // Independently recomputed field addresses can use distinct ADD
    // occurrences while carrying the same pointer and displacement.
    // Only the memory-address comparison opts into this pure integer
    // identity. Other transforms and all value/guard occurrence roots
    // retain their exact producer identity. Widths, relocation owners,
    // complete operands and nested roots still have to agree below.
    const bool PureAddressArithmetic =
        CompareAddressArithmetic &&
        A->K == ResolverValueExpr::Kind::Transform && A->HasOpcode &&
        A->Root.starts_with("T:") && B->Root.starts_with("T:") &&
        (A->Opcode == NdOp::INT_ADD || A->Opcode == NdOp::INT_SUB) &&
        A->Size > 0 && A->Size <= sizeof(uint64_t) && A->Inputs.size() == 2;
    if ((!PureAddressArithmetic &&
         !budgetedResolverRootsEqual(A->Root, B->Root, consume)) ||
        A->Opcode != B->Opcode || A->HasOpcode != B->HasOpcode ||
        A->ConstraintKind != B->ConstraintKind ||
        A->ScalarModelOrigin != B->ScalarModelOrigin ||
        A->Inputs.size() != B->Inputs.size())
      return false;
    // Inputs own these immutable nodes for this merge. Reuse only completed
    // child equality at the same depth, after the ordinary node/root checks.
    // Small merges keep the ordinary walk without allocating a table.
    const bool Retain = WorkBudget && (Comparisons || ++ComparedPairs > 16);
    size_t Slot = 0;
    size_t WorkBefore = 0;
    if (Retain) {
      if (!Comparisons)
        Comparisons = std::make_unique<ComparisonTable>();
      Slot = ((reinterpret_cast<uintptr_t>(A.get()) >> 4) ^
              (reinterpret_cast<uintptr_t>(B.get()) >> 3) ^
              (uint64_t{Depth} * 2654435761U)) %
             Comparisons->size();
      const auto &Saved = (*Comparisons)[Slot];
      // ConsumeWork debits WorkBudget. Replay the remaining child work,
      // including on exhaustion; never renew the account.
      if (Saved.A == A.get() && Saved.B == B.get() && Saved.Depth == Depth)
        return consume(Saved.Work);
      WorkBefore = *WorkBudget;
    }
    if (!Self(Self, A->Input, B->Input, Depth + 1))
      return false;
    for (size_t I = 0; I < A->Inputs.size(); ++I)
      if (!Self(Self, A->Inputs[I], B->Inputs[I], Depth + 1))
        return false;
    if (Retain && *WorkBudget <= WorkBefore)
      (*Comparisons)[Slot] = {A.get(), B.get(), WorkBefore - *WorkBudget,
                              Depth};
    return true;
  };
  if (std::all_of(Incoming.begin(), Incoming.end(),
                  [&](const ResolverResult &R) {
                    return R.Kind == ResolverResultKind::Cycle ||
                           Same(Same, Common, R.Value, /*Depth=*/0);
                  })) {
    // Equal filtered values on two incoming edges still prove a real CFG
    // join. Retain that provenance for joined-domain queries after numerical
    // deduplication; a predicate union or a SELECT never requests this marker.
    if (RetainIdenticalPredecessorMerge) {
      if (!consume(2))
        return resolverInvalid();
      return resolverValue(
          budgetedResolverMerge(Common->Size, MergeRoot, {Common}, consume));
    }
    return resolverValue(Common);
  }
  if (WorkExhausted)
    return resolverInvalid();
  if (MergeRoot.empty())
    return resolverInvalid();
  const uint16_t Size = Common ? Common->Size : 0;
  if (!consume(ValueCount) || Size == 0 ||
      std::any_of(Incoming.begin(), Incoming.end(),
                  [&](const ResolverResult &R) {
                    return R.Kind != ResolverResultKind::Cycle &&
                           (!R.Value || R.Value->Size != Size);
                  }))
    return resolverInvalid();
  std::vector<ResolverValue> Values;
  Values.reserve(Incoming.size());
  for (const ResolverResult &R : Incoming)
    if (R.Kind != ResolverResultKind::Cycle)
      Values.push_back(R.Value);
  return resolverValue(
      budgetedResolverMerge(Size, MergeRoot, std::move(Values), consume));
}

} // namespace

// Reuse an immutable proof graph and bounded value-query outcomes.
// Every graph input is compared by value. Batch reuse additionally binds all
// query inputs and proof modes, and pays its original work charge. A stored
// refusal remains incomplete; it never supplies a proof for a failed query.
struct CFGBuilder::ResolverGraphCache {
  struct StorageOwner {
    va_t Branch;
    bool HasTargets;
    std::vector<JumpTableStorageRange> Ranges;
    std::optional<JumpTableStorageRange> ImplicitRange;
  };

  std::vector<LowOp> OwnedOps;
  std::vector<std::vector<va_t>> OwnedTargets;
  std::vector<ResolverInsnSnapshot> Snapshot;
  std::set<va_t> BlockStarts;
  std::set<va_t> Roots;
  std::map<va_t, std::set<va_t>> ConditionalRoots;
  std::vector<StorageOwner> Owners;
  size_t Work;
  ResolverFlowGraph Graph;
  // The input payload retainedPayload accounted for.
  size_t Payload;
  // The next older graph the builder still retains.  Each retained graph is
  // validated in full on lookup, so their order affects only which one a
  // lookup compares first.
  mutable std::shared_ptr<const ResolverGraphCache> Older;

  // Image bytes and loader metadata do not change within buildOnce; it resets
  // this cache before another build. C++ const alone does not establish that
  // contract (VerifiedFunctionEntries is mutable during earlier discovery).
  // The occurrence inventories, unlike image metadata, can change between
  // proposal rounds and must be frozen and compared in full.
  struct ValueContext {
    const BinaryImage *Image;
    Arch Architecture;
    InstructionMode Mode;
    BinaryFormat Format;
    BinaryFormat ABI;
    uint32_t PointerSize;
    va_t Entry;
    std::vector<RelocatedInstructionAddressOccurrence> Addresses;
    std::vector<RelocatedInstructionScalarModelOccurrence> ScalarModels;
  };
  struct ValueBatch {
    std::vector<JumpTableValueQuery> Queries;
    uint32_t Depth;
    size_t MatchBudget;
    std::optional<size_t> FiniteSymbolBudget;
    bool QueryCompletion;
    bool FeasibleMasks;
    bool WithConstants;
    bool Complete;
    std::vector<bool> Results;
    std::vector<bool> Completions;
    std::vector<JumpTableFeasibleSet> Masks;
    std::vector<std::optional<uint64_t>> Constants;
    size_t Work;
    size_t Bytes;

    bool matches(const std::vector<JumpTableValueQuery> &Input,
                 uint32_t InputDepth, size_t InputMatchBudget,
                 std::optional<size_t> InputFiniteSymbolBudget,
                 bool InputQueryCompletion, bool InputFeasibleMasks,
                 bool InputConstants) const {
      return Depth == InputDepth && MatchBudget == InputMatchBudget &&
             FiniteSymbolBudget == InputFiniteSymbolBudget &&
             QueryCompletion == InputQueryCompletion &&
             FeasibleMasks == InputFeasibleMasks &&
             WithConstants == InputConstants && Queries == Input;
    }
  };
  static constexpr size_t MaxValueBatches =
      ::neverd::limits::ir::kJumpTableResolverSliceMaxValueBatches;
  static constexpr size_t MaxValueBytes =
      ::neverd::limits::ir::kJumpTableResolverSliceMaxValueBytes;
  mutable std::optional<ValueContext> QueryContext;
  mutable std::list<ValueBatch> ValueBatches;
  mutable size_t ValueBytes = 0;
  mutable size_t ValueHits = 0;

  // Control queries need only the frozen graph, the ordered branch inventory
  // and the load address. Their answers do not depend on value reconstruction
  // modes or relocation occurrence inventories. Keep their much smaller
  // payload under an independent bound; an incomplete traversal is never
  // published, and a hit must pay the entire original traversal charge.
  struct ConditionBatch {
    std::vector<va_t> Branches;
    va_t Load;
    std::vector<std::optional<bool>> Results;
    size_t Work;
    size_t Bytes;
  };
  static constexpr size_t MaxConditionBatches =
      ::neverd::limits::ir::kJumpTableResolverSliceMaxConditionBatches;
  static constexpr size_t MaxConditionBytes =
      ::neverd::limits::ir::kJumpTableResolverSliceMaxConditionBytes;
  mutable std::list<ConditionBatch> ConditionBatches;
  mutable size_t ConditionBytes = 0;

  const ConditionBatch *findConditions(llvm::ArrayRef<va_t> Branches, va_t Load,
                                       size_t Available) const {
    for (auto It = ConditionBatches.begin(); It != ConditionBatches.end(); ++It)
      if (It->Load == Load && It->Work <= Available &&
          llvm::ArrayRef<va_t>(It->Branches) == Branches) {
        ConditionBatches.splice(ConditionBatches.begin(), ConditionBatches, It);
        return &ConditionBatches.front();
      }
    return nullptr;
  }

  void rememberConditions(llvm::ArrayRef<va_t> Branches, va_t Load,
                          const std::vector<std::optional<bool>> &Results,
                          size_t Work) const {
    constexpr size_t FixedBytes = sizeof(ConditionBatch) + 24 * sizeof(void *);
    constexpr size_t PerQuery = sizeof(va_t) + sizeof(std::optional<bool>);
    if (Branches.size() != Results.size() ||
        Branches.size() > (MaxConditionBytes - FixedBytes) / PerQuery)
      return;
    ConditionBatch Batch{
        {Branches.begin(), Branches.end()}, Load, Results, Work, FixedBytes};
    // Check actual capacities before admitting or evicting anything.
    auto Account = [&](size_t Count, size_t Size) {
      if (Count > (MaxConditionBytes - Batch.Bytes) / Size)
        return false;
      Batch.Bytes += Count * Size;
      return true;
    };
    if (!Account(Batch.Branches.capacity(), sizeof(va_t)) ||
        !Account(Batch.Results.capacity(), sizeof(std::optional<bool>)))
      return;
    while (!ConditionBatches.empty() &&
           (ConditionBatches.size() >= MaxConditionBatches ||
            Batch.Bytes > MaxConditionBytes - ConditionBytes)) {
      ConditionBytes -= ConditionBatches.back().Bytes;
      ConditionBatches.pop_back();
    }
    ConditionBytes += Batch.Bytes;
    ConditionBatches.push_front(std::move(Batch));
  }

  static bool accountValueBytes(size_t &Bytes, size_t Count, size_t Size) {
    if (Bytes > MaxValueBytes || Count > (MaxValueBytes - Bytes) / Size)
      return false;
    Bytes += Count * Size;
    return true;
  }

  template <typename T>
  static bool accountValueVector(size_t &Bytes, const std::vector<T> &Values,
                                 bool Capacity) {
    const size_t Count = Capacity ? Values.capacity() : Values.size();
    // Include conservative allocation overhead. For vector<bool>, counting
    // one byte per capacity bit deliberately overestimates its packed storage.
    return !Count || (accountValueBytes(Bytes, 8, sizeof(void *)) &&
                      accountValueBytes(Bytes, Count, sizeof(T)));
  }

  static std::optional<size_t> valueContextBytes(
      const std::vector<RelocatedInstructionAddressOccurrence> &Addresses,
      const std::vector<RelocatedInstructionScalarModelOccurrence> &Models,
      bool Capacity) {
    size_t Bytes = sizeof(ValueContext);
    if (!accountValueVector(Bytes, Addresses, Capacity) ||
        !accountValueVector(Bytes, Models, Capacity))
      return std::nullopt;
    for (const auto &Occurrence : Addresses)
      if (!accountValueVector(Bytes, Occurrence.ArithmeticProof, Capacity))
        return std::nullopt;
    return Bytes;
  }

  static std::optional<size_t> valueBatchBytes(
      const std::vector<JumpTableValueQuery> &Queries,
      const std::vector<bool> &Results, const std::vector<bool> *Completions,
      const std::vector<JumpTableFeasibleSet> *Masks,
      const std::vector<std::optional<uint64_t>> *Constants, bool Capacity) {
    size_t Bytes = sizeof(ValueBatch) + 8 * sizeof(void *);
    if (!accountValueVector(Bytes, Queries, Capacity) ||
        !accountValueVector(Bytes, Results, Capacity) ||
        (Completions && !accountValueVector(Bytes, *Completions, Capacity)) ||
        (Masks && !accountValueVector(Bytes, *Masks, Capacity)) ||
        (Constants && !accountValueVector(Bytes, *Constants, Capacity)))
      return std::nullopt;
    for (const auto &Query : Queries)
      if (!accountValueVector(Bytes, Query.Alternatives, Capacity) ||
          !accountValueVector(Bytes, Query.AlternativeFrameValueOffsets,
                              Capacity) ||
          !accountValueVector(Bytes, Query.AuthenticatedFrameStoreWriters,
                              Capacity) ||
          !accountValueVector(Bytes, Query.AuthenticatedFrameMemcpyWriters,
                              Capacity) ||
          !accountValueVector(Bytes, Query.TableEdges, Capacity) ||
          !llvm::all_of(Query.TableEdges, [&](const JumpTableEdgeFact &Fact) {
            return accountValueVector(Bytes, Fact.Entries, Capacity);
          }))
        return std::nullopt;
    return Bytes;
  }

  bool valueContextMatches(const CFGBuilder &B) const {
    return QueryContext && QueryContext->Image == B.CurrentImg &&
           QueryContext->Architecture == B.CurrentImg->Arch &&
           QueryContext->Mode == B.CurrentImg->Mode &&
           QueryContext->Format == B.CurrentImg->Format &&
           QueryContext->ABI == B.CurrentImg->abiFormat() &&
           QueryContext->PointerSize == B.CurrentImg->getPointerSize() &&
           QueryContext->Entry == B.CurrentFuncEntry &&
           QueryContext->Addresses ==
               B.RelocatedInstructionAddressOccurrences &&
           QueryContext->ScalarModels ==
               B.RelocatedInstructionScalarModelOccurrences;
  }

  void clearValueBatches() const {
    ValueBatches.clear();
    QueryContext.reset();
    ValueBytes = 0;
  }

  const ValueBatch *findValueBatch(
      const CFGBuilder &B, const std::vector<JumpTableValueQuery> &Queries,
      uint32_t Depth, size_t MatchBudget, bool QueryCompletion,
      bool FeasibleMasks, bool WithConstants, size_t RemainingWork) const {
    if (!valueContextMatches(B)) {
      clearValueBatches();
      return nullptr;
    }
    for (auto It = ValueBatches.begin(); It != ValueBatches.end(); ++It)
      if (It->Work <= RemainingWork &&
          It->matches(Queries, Depth, MatchBudget,
                      B.FiniteSetSymbolEvidenceBudgetForTesting,
                      QueryCompletion, FeasibleMasks, WithConstants)) {
        ValueBatches.splice(ValueBatches.begin(), ValueBatches, It);
        ++ValueHits;
        return &ValueBatches.front();
      }
    return nullptr;
  }

  void rememberValueBatch(const CFGBuilder &B,
                          const std::vector<JumpTableValueQuery> &Queries,
                          uint32_t Depth, size_t MatchBudget, bool Complete,
                          const std::vector<bool> &Results,
                          const std::vector<bool> *Completions,
                          const std::vector<JumpTableFeasibleSet> *Masks,
                          const std::vector<std::optional<uint64_t>> *Constants,
                          size_t ColdWork) const {
    const auto EstimatedContext =
        valueContextBytes(B.RelocatedInstructionAddressOccurrences,
                          B.RelocatedInstructionScalarModelOccurrences, false);
    const auto EstimatedBatch =
        valueBatchBytes(Queries, Results, Completions, Masks, Constants, false);
    if (!EstimatedContext || !EstimatedBatch ||
        *EstimatedBatch > MaxValueBytes - *EstimatedContext)
      return;
    if (!valueContextMatches(B)) {
      clearValueBatches();
      ValueContext Context{B.CurrentImg,
                           B.CurrentImg->Arch,
                           B.CurrentImg->Mode,
                           B.CurrentImg->Format,
                           B.CurrentImg->abiFormat(),
                           B.CurrentImg->getPointerSize(),
                           B.CurrentFuncEntry,
                           B.RelocatedInstructionAddressOccurrences,
                           B.RelocatedInstructionScalarModelOccurrences};
      const auto Bytes =
          valueContextBytes(Context.Addresses, Context.ScalarModels, true);
      if (!Bytes)
        return;
      QueryContext = std::move(Context);
      ValueBytes = *Bytes;
    }
    ValueBatch Batch{Queries,
                     Depth,
                     MatchBudget,
                     B.FiniteSetSymbolEvidenceBudgetForTesting,
                     Completions != nullptr,
                     Masks != nullptr,
                     Constants != nullptr,
                     Complete,
                     Results,
                     Completions ? *Completions : std::vector<bool>{},
                     Masks ? *Masks : std::vector<JumpTableFeasibleSet>{},
                     Constants ? *Constants
                               : std::vector<std::optional<uint64_t>>{},
                     ColdWork,
                     0};
    const auto Bytes =
        valueBatchBytes(Batch.Queries, Batch.Results, &Batch.Completions,
                        &Batch.Masks, &Batch.Constants, true);
    const auto ContextBytes = valueContextBytes(
        QueryContext->Addresses, QueryContext->ScalarModels, true);
    if (!Bytes || !ContextBytes || *Bytes > MaxValueBytes - *ContextBytes)
      return;
    Batch.Bytes = *Bytes;
    // LRU eviction is deterministic for the ordered stream of query batches.
    while (!ValueBatches.empty() &&
           (ValueBatches.size() >= MaxValueBatches ||
            Batch.Bytes > MaxValueBytes - ValueBytes)) {
      ValueBytes -= ValueBatches.back().Bytes;
      ValueBatches.pop_back();
    }
    ValueBatches.push_front(std::move(Batch));
    ValueBytes += *Bytes;
  }

  static bool sameOp(const LowOp &A, const LowOp &B) {
    return A.Opcode == B.Opcode && A.MemoryOrdering == B.MemoryOrdering &&
           A.MemoryAddressSpace == B.MemoryAddressSpace &&
           A.Output == B.Output && A.NumInputs == B.NumInputs &&
           A.Addr == B.Addr && A.Seq == B.Seq &&
           std::equal(std::begin(A.Inputs), std::end(A.Inputs),
                      std::begin(B.Inputs));
  }

  static bool sameInsn(const ResolverInsnSnapshot &A,
                       const ResolverInsnSnapshot &B) {
    // Identical object bytes prove equality for these scalar records. Padding
    // differences are inconclusive: retain the complete field comparison.
    static_assert(std::is_trivially_copyable_v<LowOp>);
    return A.Addr == B.Addr && A.Size == B.Size && A.IsBranch == B.IsBranch &&
           A.IsCond == B.IsCond && A.IsCall == B.IsCall && A.IsRet == B.IsRet &&
           A.IsIndirect == B.IsIndirect &&
           A.IsOpaqueTerminator == B.IsOpaqueTerminator &&
           A.IsResumableTerminator == B.IsResumableTerminator &&
           A.IsNoReturnCall == B.IsNoReturnCall &&
           A.IsInstructionGuard == B.IsInstructionGuard &&
           A.BranchTarget == B.BranchTarget &&
           A.JumpTableTargets == B.JumpTableTargets &&
           A.Ops.size() == B.Ops.size() &&
           (A.Ops.empty() ||
            std::memcmp(A.Ops.data(), B.Ops.data(),
                        A.Ops.size() * sizeof(LowOp)) == 0 ||
            std::equal(A.Ops.begin(), A.Ops.end(), B.Ops.begin(), sameOp));
  }

  // Cap retained input payloads (kJumpTableResolverSliceCanRetainRemaining),
  // and cap graph vertices separately. A builder retains at most
  // kJumpTableResolverSliceRetainedGraphs graphs whose payloads fit that one
  // allowance together; oversized inputs use the established uncached path.
  // This bound also limits cache-comparison work. Returns the payload a
  // retained graph accounts for.
  static std::optional<size_t>
  retainedPayload(const CFGBuilder &B,
                  const std::vector<ResolverInsnSnapshot> &Input,
                  const std::set<va_t> &ProofRoots) {
    if (Input.size() > ::neverd::limits::ir::
                           kJumpTableResolverSliceCanRetainInputSizeLimit ||
        B.BlockStarts.size() >
            ::neverd::limits::ir::
                kJumpTableResolverSliceCanRetainBBlockStartsSizeLimit ||
        B.ResolvedTableInfo.size() >
            ::neverd::limits::ir::
                kJumpTableResolverSliceCanRetainBResolvedTableInfoSizeLimit)
      return std::nullopt;
    size_t Remaining =
        ::neverd::limits::ir::kJumpTableResolverSliceCanRetainRemaining;
    auto account = [&](size_t Count, size_t Size) {
      if (Count > Remaining / Size)
        return false;
      Remaining -= Count * Size;
      return true;
    };
    if (!account(Input.size(), sizeof(ResolverInsnSnapshot) +
                                   sizeof(std::vector<LowOp>) +
                                   sizeof(std::vector<va_t>)) ||
        !account(B.BlockStarts.size(), 4 * sizeof(va_t)) ||
        !account(ProofRoots.size(), 4 * sizeof(va_t)) ||
        !account(B.DiscoveredCodeRefSources.size(), 8 * sizeof(va_t)) ||
        !account(B.ResolvedTableInfo.size(), sizeof(StorageOwner)))
      return std::nullopt;
    for (const auto &I : Input)
      if (!account(I.Ops.size(), sizeof(LowOp)) ||
          !account(I.JumpTableTargets.size(), sizeof(va_t)))
        return std::nullopt;
    for (const auto &[Root, Sources] : B.DiscoveredCodeRefSources)
      if (!account(Sources.size(), 4 * sizeof(va_t)))
        return std::nullopt;
    for (const auto &[Branch, Info] : B.ResolvedTableInfo)
      if (!account(Info.StorageRanges.size(), sizeof(JumpTableStorageRange)))
        return std::nullopt;
    return ::neverd::limits::ir::kJumpTableResolverSliceCanRetainRemaining -
           Remaining;
  }

  ResolverGraphCache(const CFGBuilder &B,
                     std::vector<ResolverInsnSnapshot> &&Input,
                     const std::set<va_t> &ProofRoots, size_t GraphWork,
                     ResolverFlowGraph &&BuiltGraph, size_t RetainedPayload)
      : Snapshot(std::move(Input)), BlockStarts(B.BlockStarts),
        Roots(ProofRoots), ConditionalRoots(B.DiscoveredCodeRefSources),
        Work(GraphWork), Graph(std::move(BuiltGraph)),
        Payload(RetainedPayload) {
    // Moving the snapshot vector preserves the addresses held by LastInsn.
    // Freeze its borrowed payloads before any proposal can mutate or roll back
    // the originating instruction map or an override vector.
    // retainedPayload bounded the sum. Reserve the entire buffer before
    // publishing any slices; later appends must not invalidate earlier ones.
    size_t OpCount = 0;
    for (const auto &I : Snapshot)
      OpCount += I.Ops.size();
    OwnedOps.reserve(OpCount);
    OwnedTargets.reserve(Snapshot.size());
    for (auto &I : Snapshot) {
      if (I.Ops.empty()) {
        I.Ops = {};
      } else {
        const size_t Start = OwnedOps.size();
        OwnedOps.insert(OwnedOps.end(), I.Ops.begin(), I.Ops.end());
        I.Ops = llvm::ArrayRef<LowOp>(OwnedOps).drop_front(Start);
      }
      OwnedTargets.emplace_back(I.JumpTableTargets.begin(),
                                I.JumpTableTargets.end());
      I.JumpTableTargets = OwnedTargets.back();
    }
    Owners.reserve(B.ResolvedTableInfo.size());
    for (const auto &[Branch, Info] : B.ResolvedTableInfo) {
      const auto Rec = B.Insns.find(Branch);
      const bool HasTargets =
          Rec != B.Insns.end() && !Rec->second.JumpTableTargets.empty();
      StorageOwner Owner{Branch, HasTargets, {}, std::nullopt};
      if (HasTargets) {
        if (!Info.StorageRanges.empty())
          Owner.Ranges = Info.StorageRanges;
        else
          Owner.ImplicitRange = implicitJumpTableStorageRange(
              Info, Rec->second.JumpTableTargets.size());
      }
      Owners.push_back(std::move(Owner));
    }
  }

  bool matches(const CFGBuilder &B,
               const std::vector<ResolverInsnSnapshot> &Input,
               const std::set<va_t> &ProofRoots) const {
    if (BlockStarts != B.BlockStarts || Roots != ProofRoots ||
        ConditionalRoots != B.DiscoveredCodeRefSources ||
        Owners.size() != B.ResolvedTableInfo.size() ||
        Snapshot.size() != Input.size() ||
        !std::equal(Snapshot.begin(), Snapshot.end(), Input.begin(), sameInsn))
      return false;
    // The storage callback always receives the graph's active-owner filter.
    // Preserve every visited map key (including absent/empty instructions),
    // range order, and the implicit range: these determine both its result and
    // its exact work charge. PublishedReachableInsns is not read on this path.
    size_t I = 0;
    for (const auto &[Branch, Info] : B.ResolvedTableInfo) {
      const auto &Owner = Owners[I++];
      const auto Rec = B.Insns.find(Branch);
      const bool HasTargets =
          Rec != B.Insns.end() && !Rec->second.JumpTableTargets.empty();
      if (Owner.Branch != Branch || Owner.HasTargets != HasTargets)
        return false;
      if (!HasTargets)
        continue;
      if (Owner.Ranges != Info.StorageRanges)
        return false;
      if (Info.StorageRanges.empty() &&
          Owner.ImplicitRange != implicitJumpTableStorageRange(
                                     Info, Rec->second.JumpTableTargets.size()))
        return false;
    }
    return true;
  }

  // The value and control projections must use exactly the same graph owner
  // and storage callback. A local lease keeps pointer-bearing snapshots alive
  // even when a nested query evicts the graph from the builder's retained set.
  struct Lease {
    std::shared_ptr<const ResolverGraphCache> Cached;
    std::optional<ResolverFlowGraph> Fresh;
    const ResolverFlowGraph &graph() const {
      return Cached ? Cached->Graph : *Fresh;
    }
  };

  // Make Entry the most recently used retained graph. Older graphs stay only
  // while at most kJumpTableResolverSliceRetainedGraphs of them, together with
  // Entry, fit one builder's payload allowance.
  static void promote(std::shared_ptr<const ResolverGraphCache> &Newest,
                      const std::shared_ptr<const ResolverGraphCache> &Entry) {
    if (Newest == Entry)
      return;
    for (const ResolverGraphCache *Node = Newest.get(); Node;
         Node = Node->Older.get())
      if (Node->Older == Entry) {
        Node->Older = Entry->Older;
        break;
      }
    Entry->Older = std::move(Newest);
    Newest = Entry;
    const ResolverGraphCache *Last = Newest.get();
    size_t Kept = 1;
    size_t Payload = Last->Payload;
    while (const ResolverGraphCache *Next = Last->Older.get()) {
      if (Kept == ::neverd::limits::ir::kJumpTableResolverSliceRetainedGraphs ||
          Payload >
              ::neverd::limits::ir::kJumpTableResolverSliceCanRetainRemaining ||
          Next->Payload >
              ::neverd::limits::ir::kJumpTableResolverSliceCanRetainRemaining -
                  Payload)
        break;
      Payload += Next->Payload;
      ++Kept;
      Last = Next;
    }
    Last->Older.reset();
  }

  static Lease acquire(const CFGBuilder &B,
                       std::vector<ResolverInsnSnapshot> &Snapshot,
                       const std::set<va_t> &ProofRoots, size_t *Budget,
                       bool &Complete) {
    Lease Result;
    Complete = false;
    // An unmetered query keeps its own graphs, whose charge it never records:
    // a metered query reuses only a graph that pays its cold charge.
    std::shared_ptr<const ResolverGraphCache> &Retained =
        Budget ? B.CachedResolverGraph : B.CachedUnmeteredResolverGraph;
    for (std::shared_ptr<const ResolverGraphCache> Entry = Retained; Entry;
         Entry = Entry->Older) {
      if (!Entry->matches(B, Snapshot, ProofRoots))
        continue;
      Complete = consumeResolverGraphWork(Budget, Entry->Work);
      if (Complete) {
        Result.Cached = Entry;
        promote(Retained, Entry);
      }
      return Result;
    }
    const size_t Before = Budget ? *Budget : 0;
    Result.Fresh.emplace(buildResolverFlowGraph(
        Snapshot, B.BlockStarts, ProofRoots, B.DiscoveredCodeRefSources,
        [&](va_t Address, const std::set<va_t> *ActiveOwners) {
          return B.resolvedJumpTableOwnsStorageAddress(Address, ActiveOwners,
                                                       Budget);
        },
        Budget, &Complete));
    if (Complete)
      if (const auto Payload = retainedPayload(B, Snapshot, ProofRoots)) {
        Result.Cached = std::make_shared<ResolverGraphCache>(
            B, std::move(Snapshot), ProofRoots, Budget ? Before - *Budget : 0,
            std::move(*Result.Fresh), *Payload);
        promote(Retained, Result.Cached);
      }
    return Result;
  }
};

// A const resolver invocation can ask many value questions about one graph.
// Keep its already-validated graph alive without copying/comparing every LowOp
// again. The caller's stack scope owns the immutability contract; this state
// still owns and compares temporary override payloads and the current roots.
struct CFGBuilder::ResolverQueryState {
  std::shared_ptr<const ResolverGraphCache> Graph;
  size_t SnapshotWork;
  va_t Branch;
  std::optional<std::vector<va_t>> Targets;
  std::optional<std::set<va_t>> SharedBranches;
  std::optional<std::map<va_t, std::vector<va_t>>> Edges;

  template <typename T>
  static bool sameInput(const std::optional<T> &Saved, const T *Input) {
    return Input ? Saved && *Saved == *Input : !Saved;
  }

  bool matches(const std::set<va_t> &Roots, va_t InputBranch,
               const std::vector<va_t> *InputTargets,
               const std::set<va_t> *InputSharedBranches,
               const std::map<va_t, std::vector<va_t>> *InputEdges) const {
    return Branch == InputBranch && Graph->Roots == Roots &&
           sameInput(Targets, InputTargets) &&
           sameInput(SharedBranches, InputSharedBranches) &&
           sameInput(Edges, InputEdges);
  }

  // One scope retains one bounded graph plus at most 64 KiB of override keys.
  // Oversized keys take the ordinary snapshot-validation path. Account tree
  // nodes conservatively before copying any caller-controlled container.
  static bool canRetain(const std::vector<va_t> *InputTargets,
                        const std::set<va_t> *InputSharedBranches,
                        const std::map<va_t, std::vector<va_t>> *InputEdges) {
    size_t Remaining =
        64 * 1024 - sizeof(ResolverQueryState) - 16 * sizeof(void *);
    auto account = [&](size_t Count, size_t Size) {
      if (Count > Remaining / Size)
        return false;
      Remaining -= Count * Size;
      return true;
    };
    if (InputTargets && !account(InputTargets->size(), sizeof(va_t)))
      return false;
    if (InputSharedBranches && !account(InputSharedBranches->size(),
                                        sizeof(va_t) + 8 * sizeof(void *)))
      return false;
    if (InputEdges) {
      if (!account(InputEdges->size(),
                   sizeof(std::pair<const va_t, std::vector<va_t>>) +
                       8 * sizeof(void *)))
        return false;
      for (const auto &[Branch, Targets] : *InputEdges)
        if (!account(Targets.size(), sizeof(va_t)))
          return false;
    }
    return true;
  }

  ResolverQueryState(std::shared_ptr<const ResolverGraphCache> Graph,
                     size_t SnapshotWork, va_t Branch,
                     const std::vector<va_t> *InputTargets,
                     const std::set<va_t> *InputSharedBranches,
                     const std::map<va_t, std::vector<va_t>> *InputEdges)
      : Graph(std::move(Graph)), SnapshotWork(SnapshotWork), Branch(Branch) {
    if (InputTargets)
      Targets = *InputTargets;
    if (InputSharedBranches)
      SharedBranches = *InputSharedBranches;
    if (InputEdges)
      Edges = *InputEdges;
  }
};

std::array<size_t, 3>
CFGBuilder::resolverValueQueryCacheStatsForTesting(bool Unmetered) const {
  const auto &Graph =
      Unmetered ? CachedUnmeteredResolverGraph : CachedResolverGraph;
  if (!Graph)
    return {};
  return {Graph->ValueHits, Graph->ValueBatches.size(), Graph->ValueBytes};
}

//===----------------------------------------------------------------------===//
// sliceBackForTableBase — backward data-flow slicing
//===----------------------------------------------------------------------===//

bool CFGBuilder::sliceBackForTableBase(const InsnRecord &Rec,
                                       JumpTableInfo &Info) {
  bool FoundBase = false;
  bool FoundSize = false;
  bool SawLoad = false;
  uint16_t LoadWidth = 0;

  for (int I = static_cast<int>(Rec.Ops.size()) - 1; I >= 0; --I) {
    if (Rec.Ops[I].Opcode != NdOp::INDIR_BR)
      continue;

    int Depth = 0;
    for (int J = I - 1; J >= 0 && Depth < limits::kMaxSliceDepth; --J) {
      ++Depth;
      auto &Op = Rec.Ops[J];
      switch (Op.Opcode) {
      case NdOp::INT_ADD:
        if (!FoundBase && Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
            Op.Inputs[1].Offset != 0) {
          Info.setBaseAddr(Op.Inputs[1].Offset);
          FoundBase = true;
        } else if (!FoundBase && Op.NumInputs >= 2 && Op.Inputs[0].isConst() &&
                   Op.Inputs[0].Offset != 0) {
          Info.setBaseAddr(Op.Inputs[0].Offset);
          FoundBase = true;
        }
        break;

      case NdOp::INT_MULT:
        if (!FoundSize && Op.NumInputs >= 2 && Op.Inputs[1].isConst()) {
          Info.EntrySize = static_cast<uint16_t>(Op.Inputs[1].Offset);
          FoundSize = true;
        }
        break;

      case NdOp::INT_LEFT:
        if (!FoundSize && Op.NumInputs >= 2 && Op.Inputs[1].isConst()) {
          uint64_t Shift = Op.Inputs[1].Offset;
          if (Shift <= limits::kMaxShiftForEntrySize) {
            Info.EntrySize = static_cast<uint16_t>(1u << Shift);
            FoundSize = true;
          }
        }
        break;

      case NdOp::INT_RIGHT:
      case NdOp::INT_ASHR:
        if (!FoundSize && Op.NumInputs >= 2 && Op.Inputs[1].isConst()) {
          uint64_t Shift = Op.Inputs[1].Offset;
          if (Shift <= limits::kMaxShiftForEntrySize && Op.Output.Size > 0) {
            Info.EntrySize = Op.Output.Size;
            FoundSize = true;
          }
        }
        break;

      case NdOp::INT_SEXT:
        Info.IsSigned = true;
        Info.IsRelative = true;
        break;

      case NdOp::INT_ZEXT:
        if (!Info.IsSigned)
          Info.IsRelative = true;
        break;

      case NdOp::SUBBYTES:
        if (!FoundSize && Op.Output.Size > 0 &&
            Op.Output.Size <= limits::kMaxEntryBytes) {
          Info.EntrySize = Op.Output.Size;
          FoundSize = true;
        }
        break;

      case NdOp::COPY:
        break;

      case NdOp::LOAD:
        SawLoad = true;
        LoadWidth = Op.Output.Size;
        if (Info.TargetLoads.empty())
          Info.TargetLoads.push_back(
              {Op.Output, Op.Addr, Op.Seq, /*DefinedAtPoint=*/true});
        if (Op.NumInputs >= 1 && Op.Inputs[0].isConst() && !FoundBase) {
          Info.setBaseAddr(Op.Inputs[0].Offset);
          FoundBase = true;
        }
        break;

      default:
        break;
      }
    }
    break;
  }

  if (SawLoad && !FoundSize && LoadWidth > 0 &&
      LoadWidth <= limits::kMaxEntryBytes) {
    Info.EntrySize = LoadWidth;
    FoundSize = true;
  }

  if (SawLoad && FoundBase && LoadWidth > 0 &&
      LoadWidth < limits::kMaxEntryBytes)
    Info.IsRelative = true;

  return FoundBase && FoundSize;
}

//===----------------------------------------------------------------------===//
// tryRelativeTable — PIC-relative jump table detection
//===----------------------------------------------------------------------===//

// The backward-slicing helpers (reachingDefIdx, traceToRegister,
// scaledIndexReg, ...) are declared in JumpTableResolverDetail.h and defined
// further below; the relative-table heuristic uses them to reject spill/reload
// relays.

/// Whether the LOAD address \p AddrV (defined before \p FromIdx in \p Ops) is a
/// plain stack/frame slot — `frameReg` or `frameReg + const`, with no scaled
/// index.  An indirect jump dispatched through such a load is a spill/reload
/// relay (`mov [esp+k], target; jmp *[esp+k]`): the computed target was stored
/// there a few instructions earlier, so the single-instruction relative-table
/// heuristic must not mistake the stack displacement for a table base.  The
/// genuine indexed table that produced the stored target is recovered by the
/// cross-instruction resolver instead.
static bool loadAddrIsFrameSlot(const std::vector<LowOp> &Ops, int FromIdx,
                                NdVar AddrV, const TargetRegInfo &TRI) {
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    if (AddrV.isReg())
      return TRI.isFrameReg(AddrV.Offset);
    int D = reachingDefIdx(Ops, FromIdx, AddrV);
    if (D < 0)
      return false;
    const LowOp &A = Ops[D];
    if (A.Opcode == NdOp::COPY && A.NumInputs >= 1) {
      AddrV = A.Inputs[0];
      FromIdx = D - 1;
      continue;
    }
    if (A.Opcode != NdOp::INT_ADD || A.NumInputs < 2)
      return false;
    int CW = A.Inputs[1].isConst() ? 1 : (A.Inputs[0].isConst() ? 0 : -1);
    if (CW < 0)
      return false; // base + base: not a simple frame slot
    if (scaledIndexReg(Ops, D - 1, A.Inputs[1 - CW]) != InvalidVA)
      return false; // base + index*scale: a genuine table access
    uint64_t Reg = traceToRegister(Ops, D - 1, A.Inputs[1 - CW]);
    return Reg != InvalidVA && TRI.isFrameReg(Reg);
  }
  return false;
}

bool CFGBuilder::tryRelativeTable(const BinaryImage &Img, const InsnRecord &Rec,
                                  JumpTableInfo &Info) {
  va_t CodeBase = 0;
  va_t TableBase = 0;
  uint16_t LoadSize = 0;
  bool HasSext = false;

  for (int I = static_cast<int>(Rec.Ops.size()) - 1; I >= 0; --I) {
    if (Rec.Ops[I].Opcode != NdOp::INDIR_BR)
      continue;

    for (int J = I - 1; J >= 0; --J) {
      auto &Op = Rec.Ops[J];
      if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs >= 2) {
        if (Op.Inputs[1].isConst() && Op.Inputs[1].Offset != 0) {
          CodeBase = Op.Inputs[1].Offset;
          break;
        }
        if (Op.Inputs[0].isConst() && Op.Inputs[0].Offset != 0) {
          CodeBase = Op.Inputs[0].Offset;
          break;
        }
      }
    }

    for (int J = I - 1; J >= 0; --J) {
      auto &Op = Rec.Ops[J];
      if (Op.Opcode == NdOp::INT_SEXT)
        HasSext = true;
      if (Op.Opcode == NdOp::LOAD) {
        // Reject a spill/reload relay: a target loaded from a frame slot is not
        // a table entry, and its stack displacement must not be read as a table
        // base.  Defer to the cross-instruction resolver for the real table.
        const NdVar &LAddr = (Op.NumInputs >= 2) ? Op.Inputs[1] : Op.Inputs[0];
        if (loadAddrIsFrameSlot(Rec.Ops, J - 1, LAddr,
                                getTargetRegInfo(Img.Arch)))
          return false;
        LoadSize = Op.Output.Size;
        Info.TargetLoads = {
            {Op.Output, Op.Addr, Op.Seq, /*DefinedAtPoint=*/true}};
        for (int K = J - 1; K >= 0; --K) {
          if (Rec.Ops[K].Opcode == NdOp::INT_ADD && Rec.Ops[K].NumInputs >= 2) {
            if (Rec.Ops[K].Inputs[1].isConst())
              TableBase = Rec.Ops[K].Inputs[1].Offset;
            else if (Rec.Ops[K].Inputs[0].isConst())
              TableBase = Rec.Ops[K].Inputs[0].Offset;
            break;
          }
        }
        break;
      }
    }
    break;
  }

  if (CodeBase == 0 || LoadSize == 0)
    return false;

  if (!Img.hasExecutableCodeOwnerAt(CodeBase, ExecutableCodeOwners))
    return false;

  if (TableBase == 0)
    TableBase = CodeBase;

  Info.setBaseAddr(TableBase);
  Info.EntrySize = LoadSize;
  Info.IsRelative = true;
  Info.IsSigned = HasSext || (LoadSize < limits::kMaxEntryBytes);
  return true;
}

//===----------------------------------------------------------------------===//
// tryCrossInstrRelativeTable — PIC table whose base is set in a prior insn
//===----------------------------------------------------------------------===//

/// Reaching-definition index of `V` searching backward from `FromIdx`.
int reachingDefIdx(const std::vector<LowOp> &Ops, int FromIdx, const NdVar &V) {
  for (int I = FromIdx; I >= 0; --I) {
    const NdVar &O = Ops[I].Output;
    if (O.Space == V.Space && O.Offset == V.Offset)
      return I;
  }
  return -1;
}

template <typename Previous>
static int addressDefinition(const std::vector<LowOp> &Ops, int FromIdx,
                             const NdVar &Address, uint16_t PointerSize,
                             Previous &&ReachingDefinition) {
  int Def = ReachingDefinition(FromIdx, Address);
  for (int Depth = 0; Def >= 0 && Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    const LowOp &Transport = Ops[Def];
    if (Transport.NumInputs < 1 ||
        (!Transport.Inputs[0].isReg() && !Transport.Inputs[0].isTemp()))
      break;
    const bool GuestAddressWiden = Transport.Opcode == NdOp::INT_ZEXT &&
                                   PointerSize != 0 &&
                                   Transport.Inputs[0].Size == PointerSize &&
                                   Transport.Output.Size >= PointerSize;
    if (Transport.Opcode != NdOp::COPY && !GuestAddressWiden)
      break;
    Def = ReachingDefinition(Def - 1, Transport.Inputs[0]);
  }
  return Def;
}

int jumpTableAddressDef(const std::vector<LowOp> &Ops, int FromIdx,
                        const NdVar &Address, uint16_t PointerSize) {
  return addressDefinition(Ops, FromIdx, Address, PointerSize,
                           [&](int From, const NdVar &Value) {
                             return reachingDefIdx(Ops, From, Value);
                           });
}

int jumpTableAddressDef(const std::vector<LowOp> &Ops, int FromIdx,
                        const NdVar &Address, uint16_t PointerSize,
                        detail::ResolverExactDefinitions &Definitions) {
  return addressDefinition(Ops, FromIdx, Address, PointerSize,
                           [&](int From, const NdVar &Value) {
                             return Definitions.previous(
                                 Ops, From, Value, [](size_t) { return true; });
                           });
}

std::optional<ValueUse> jumpAddressUse(llvm::ArrayRef<LowOp> Ops,
                                       uint16_t PointerSize,
                                       uint32_t InsnAlignment) {
  int At = static_cast<int>(Ops.size()) - 1;
  while (At >= 0 && Ops[At].Opcode != NdOp::INDIR_BR)
    --At;
  if (At < 0 || Ops[At].NumInputs < 1)
    return std::nullopt;
  ValueUse Address{Ops[At].Inputs[0], Ops[At].Addr, Ops[At].Seq};
  const uint64_t Bits =
      PointerSize < 8 ? (uint64_t{1} << (PointerSize * 8)) - 1 : ~uint64_t{0};
  while (Address.Value.isTemp()) {
    while (--At >= 0 && Ops[At].Output != Address.Value)
      ;
    if (At < 0 || Ops[At].NumInputs < 2 || !Ops[At].Inputs[1].isConst() ||
        Ops[At].Output.Size != PointerSize ||
        Ops[At].Inputs[0].Size != PointerSize)
      break;
    const uint64_t Constant = Ops[At].Inputs[1].Offset & Bits;
    const bool Aligns =
        Ops[At].Opcode == NdOp::INT_AND && (~Constant & Bits) < InsnAlignment;
    if (!Aligns && (Ops[At].Opcode != NdOp::INT_ADD || Constant != 0))
      break;
    Address = {Ops[At].Inputs[0], Ops[At].Addr, Ops[At].Seq};
  }
  return Address;
}

/// Trace a nd-var backward through COPY chains to a plain register.
uint64_t traceToRegister(const std::vector<LowOp> &Ops, int FromIdx, NdVar V) {
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    if (V.isReg())
      return V.Offset;
    if (!V.isTemp())
      return InvalidVA;
    int D = reachingDefIdx(Ops, FromIdx, V);
    if (D < 0 || Ops[D].Opcode != NdOp::COPY || Ops[D].NumInputs < 1)
      return InvalidVA;
    V = Ops[D].Inputs[0];
    FromIdx = D - 1;
  }
  return InvalidVA;
}

/// Trace a register back through reaching value-preserving definitions (COPY,
/// ZEXT/SEXT, low-half SUBBYTES) within the op list to its ultimate source
/// register.  Unlike traceToRegister this follows register->register copies and
/// register<-temp chains, recovering e.g. the `mov ecx,edi` or the
/// `movzbl sil,eax` (lifted as ZEXT of a SUBBYTES temp) that aliases a switch
/// index before it is used to address the table — so a guard on the original
/// register (`cmp edi,N` / `cmpb sil,N`) is still matched to the table index.
uint64_t traceRegSource(const std::vector<LowOp> &Ops, int FromIdx,
                        uint64_t RegOff) {
  NdVar Cur = NdVar::reg(RegOff, 8);
  uint64_t LastReg = RegOff;
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    int D = -1;
    for (int I = FromIdx; I >= 0; --I) {
      const NdVar &O = Ops[I].Output;
      if (O.Space == Cur.Space && O.Offset == Cur.Offset) {
        D = I;
        break;
      }
    }
    if (D < 0)
      return LastReg;
    const LowOp &Op = Ops[D];
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      if (Op.NumInputs < 1 || (!Op.Inputs[0].isReg() && !Op.Inputs[0].isTemp()))
        return LastReg;
      Cur = Op.Inputs[0];
      break;
    case NdOp::SUBBYTES:
      if (Op.NumInputs < 2 ||
          (!Op.Inputs[0].isReg() && !Op.Inputs[0].isTemp()) ||
          !Op.Inputs[1].isConst() || Op.Inputs[1].Offset != 0)
        return LastReg;
      Cur = Op.Inputs[0];
      break;
    default:
      return LastReg;
    }
    if (Cur.isReg())
      LastReg = Cur.Offset;
    FromIdx = D - 1;
  }
  return LastReg;
}

/// Like traceToRegister but also follows zero/sign-extension and low-half
/// subpiece.  Recovers the index register of a scaled table index that was
/// widened before scaling — e.g. AArch64 `ldr x,[base,w,uxtw #3]`, where the
/// 32-bit index is zero-extended (INT_ZEXT) ahead of the `<<3`.
static uint64_t traceIndexToRegister(const std::vector<LowOp> &Ops, int FromIdx,
                                     NdVar V) {
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    if (V.isReg())
      return V.Offset;
    if (!V.isTemp())
      return InvalidVA;
    int D = reachingDefIdx(Ops, FromIdx, V);
    if (D < 0)
      return InvalidVA;
    const LowOp &Op = Ops[D];
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      if (Op.NumInputs < 1)
        return InvalidVA;
      V = Op.Inputs[0];
      break;
    case NdOp::SUBBYTES:
      if (Op.NumInputs < 2 || !Op.Inputs[1].isConst() ||
          Op.Inputs[1].Offset != 0)
        return InvalidVA;
      V = Op.Inputs[0];
      break;
    default:
      return InvalidVA;
    }
    FromIdx = D - 1;
  }
  return InvalidVA;
}

namespace {
/// The width of the index a pair of shifts extends, half of a register.
constexpr uint32_t kRaisedBits = sizeof(uint32_t) * CHAR_BIT;

/// A shift of a whole 64-bit register by a constant.
bool shiftsWholeRegister(const LowOp &Op, NdOp Opcode) {
  return Op.Opcode == Opcode && Op.NumInputs >= 2 &&
         Op.Output.Size == sizeof(uint64_t) &&
         Op.Inputs[0].Size == sizeof(uint64_t) && Op.Inputs[1].isConst();
}
} // namespace

bool raisesLowHalf(const LowOp &Op) {
  return shiftsWholeRegister(Op, NdOp::INT_LEFT) &&
         Op.Inputs[1].Offset == kRaisedBits;
}

std::optional<uint32_t> raisedHalfScale(const LowOp &Op) {
  if (!shiftsWholeRegister(Op, NdOp::INT_RIGHT) || Op.Inputs[1].Offset == 0 ||
      Op.Inputs[1].Offset > kRaisedBits)
    return std::nullopt;
  return kRaisedBits - static_cast<uint32_t>(Op.Inputs[1].Offset);
}

int raisedHalfSource(const std::vector<LowOp> &Ops, int Second) {
  if (!raisedHalfScale(Ops[Second]))
    return -1;
  // The first shift writes a register, which is one copy.
  int First = reachingDefIdx(Ops, Second - 1, Ops[Second].Inputs[0]);
  if (First >= 0 && Ops[First].Opcode == NdOp::COPY)
    First = reachingDefIdx(Ops, First - 1, Ops[First].Inputs[0]);
  return First >= 0 && raisesLowHalf(Ops[First]) ? First : -1;
}

// DEXT rd,rs,0,32 reads the original selector and clears its high half.
// The range guard on that full operand must still prove the selector small
// enough to make the extraction lossless, as for the pair of shifts above.
bool extractsLowWord(const LowOp &Shift, const LowOp &Mask) {
  return shiftsWholeRegister(Shift, NdOp::INT_RIGHT) && Shift.NumInputs == 2 &&
         Shift.Inputs[1].Offset == 0 && Shift.Output.isTemp() &&
         Shift.Addr == Mask.Addr && Mask.Opcode == NdOp::INT_AND &&
         Mask.NumInputs == 2 && Mask.Inputs[0] == Shift.Output &&
         Mask.Inputs[1].isConst() &&
         Mask.Inputs[1].Offset == std::numeric_limits<uint32_t>::max() &&
         Mask.Output.Size == sizeof(uint64_t);
}

enum class IndexLane { Full, MIPSWord, MIPS64 };

/// If a nd-var is a scaled index (traced through COPY/ZEXT/SEXT to an
/// INT_MULT(reg, const>1), an INT_LEFT(reg, const) or a pair of shifts that
/// also extends it), return the source index register; otherwise InvalidVA.
static uint64_t scaledIndexSource(const std::vector<LowOp> &Ops, int FromIdx,
                                  NdVar V, NdVar *IndexValue,
                                  va_t *IndexUseAddr, int *IndexUseSeq,
                                  IndexLane Lane) {
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    if (!V.isTemp() && !V.isReg())
      return InvalidVA;
    int D = reachingDefIdx(Ops, FromIdx, V);
    if (D < 0)
      return InvalidVA;
    const LowOp &Op = Ops[D];
    // The index of a pair of shifts is what the first one raises, at the full
    // width of its register.  The pair reads the low half only, which is the
    // whole index because the table's proof bounds the register by far less.
    auto indexRaisedBy = [&](int First) {
      const LowOp &Raise = Ops[First];
      if (IndexValue)
        *IndexValue = Raise.Inputs[0];
      if (IndexUseAddr)
        *IndexUseAddr = Raise.Addr;
      if (IndexUseSeq)
        *IndexUseSeq = Raise.Seq;
      return traceIndexToRegister(Ops, First - 1, Raise.Inputs[0]);
    };
    if (raisedHalfScale(Op).value_or(0) != 0)
      if (const int First = raisedHalfSource(Ops, D); First >= 0)
        return indexRaisedBy(First);
    bool Scaled = (Op.Opcode == NdOp::INT_MULT && Op.NumInputs >= 2 &&
                   Op.Inputs[1].isConst() && Op.Inputs[1].Offset > 1) ||
                  (Op.Opcode == NdOp::INT_LEFT && Op.NumInputs >= 2 &&
                   Op.Inputs[1].isConst() && Op.Inputs[1].Offset >= 1);
    if (Scaled) {
      // Keep the public selector occurrence in its logical integer lane when
      // the address calculation merely widens it before scaling.  Recording
      // the widened operand makes a 32-bit `idx + bias; cmp idx,N; zext;
      // idx*W` look like an unrelated 64-bit selector to the exact guard and
      // High/LLVM selector-plan consumers.  The ZEXT input is itself an exact
      // LowIR use occurrence; the address-role proof below still has to prove
      // that this precise value reaches the scaled LOAD address, so this does
      // not reintroduce a register-name or truncation heuristic.
      NdVar ExactIndex = Op.Inputs[0];
      va_t ExactUseAddr = Op.Addr;
      int ExactUseSeq = Op.Seq;
      const int WidenDef = reachingDefIdx(Ops, D - 1, Op.Inputs[0]);
      if (Lane == IndexLane::MIPSWord) {
        // Record the original selector at the extraction. The range guard
        // compares the full GPR, while SLL scales its low word.
        if (WidenDef < 0 || Ops[WidenDef].Addr != Op.Addr ||
            Ops[WidenDef].Output != ExactIndex || !isMIPSLowWord(Ops[WidenDef]))
          return InvalidVA;
        ExactIndex = Ops[WidenDef].Inputs[0];
        ExactUseAddr = Ops[WidenDef].Addr;
        ExactUseSeq = Ops[WidenDef].Seq;
      } else if (WidenDef >= 0 && Ops[WidenDef].Opcode == NdOp::INT_ZEXT &&
                 Ops[WidenDef].NumInputs >= 1 &&
                 Ops[WidenDef].Inputs[0].Size != 0 &&
                 Ops[WidenDef].Inputs[0].Size < Ops[WidenDef].Output.Size) {
        ExactIndex = Ops[WidenDef].Inputs[0];
        ExactUseAddr = Ops[WidenDef].Addr;
        ExactUseSeq = Ops[WidenDef].Seq;
      } else if (WidenDef >= 0 && Ops[WidenDef].Opcode == NdOp::COPY) {
        // A pair that only extends, in front of the shift that scales.
        const int Second =
            reachingDefIdx(Ops, WidenDef - 1, Ops[WidenDef].Inputs[0]);
        if (Lane == IndexLane::MIPS64 && Second > 0 &&
            extractsLowWord(Ops[Second - 1], Ops[Second]))
          return indexRaisedBy(Second - 1);
        if (Second >= 0 && raisedHalfScale(Ops[Second]) == 0)
          if (const int First = raisedHalfSource(Ops, Second); First >= 0)
            return indexRaisedBy(First);
      }
      if (IndexValue)
        *IndexValue = ExactIndex;
      if (IndexUseAddr)
        *IndexUseAddr = ExactUseAddr;
      if (IndexUseSeq)
        *IndexUseSeq = ExactUseSeq;
      return traceIndexToRegister(Ops, D - 1, Op.Inputs[0]);
    }
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      if (Op.NumInputs < 1)
        return InvalidVA;
      V = Op.Inputs[0];
      FromIdx = D - 1;
      break;
    default:
      return InvalidVA;
    }
  }
  return InvalidVA;
}

uint64_t scaledIndexReg(const std::vector<LowOp> &Ops, int FromIdx, NdVar V,
                        NdVar *IndexValue, va_t *IndexUseAddr,
                        int *IndexUseSeq) {
  return scaledIndexSource(Ops, FromIdx, V, IndexValue, IndexUseAddr,
                           IndexUseSeq, IndexLane::Full);
}

std::optional<va_t>
CFGBuilder::lookupAmbiguousI386GOTOFFField(va_t Begin, va_t End,
                                           bool &HasAdditionalField) const {
  HasAdditionalField = false;
  if (!CurrentImg || Begin > End)
    return std::nullopt;

  // Keep the actual ordered lookup and its test observer behind one bounded
  // entry point.  This makes "no debit, no lookup" structural: a zero
  // bookkeeping allowance cannot even inspect the attacker-sized field set.
  if (!consumeIncompleteBranchMarkerEvidence(
          orderedSetLookupWork(CurrentImg->AmbiguousI386GOTOFFFields.size()) +
          1))
    return std::nullopt;
  ++I386GOTOFFTombstoneLookupCountForTesting;
  auto Field = CurrentImg->AmbiguousI386GOTOFFFields.lower_bound(Begin);
  if (Field == CurrentImg->AmbiguousI386GOTOFFFields.end() || *Field > End ||
      End - *Field < 4)
    return std::nullopt;
  auto NextField = Field;
  ++NextField;
  HasAdditionalField =
      NextField != CurrentImg->AmbiguousI386GOTOFFFields.end() &&
      *NextField < End;
  return *Field;
}

bool CFGBuilder::isExactI386GOTOFFInput(const LowOp &Add,
                                        int ConstantSide) const {
  if (!CurrentImg || CurrentImg->Arch != Arch::X86 || !CurrentImg->isELF() ||
      CurrentImg->getPointerSize() != 4 || ConstantSide < 0 ||
      ConstantSide >= Add.NumInputs || Add.Output.Size != 4)
    return false;
  const NdVar &Constant = Add.Inputs[ConstantSide];
  if (!Constant.isConst() || Constant.Size != 4)
    return false;
  const auto Insn = Insns.find(Add.Addr);
  if (Insn == Insns.end() || Insn->second.IsInstructionGuard ||
      Insn->second.Size == 0 || Insn->second.Size > InvalidVA - Add.Addr)
    return false;
  const va_t End = Add.Addr + Insn->second.Size;

  const bool HasPositiveGOTOFFRole =
      Constant.Provenance == ConstantAddressProvenance::DataAddress &&
      Constant.AddressOwnerVA != InvalidVA;
  if (!HasPositiveGOTOFFRole) {
    // A multiply-owned GOTOFF field has no positive address provenance, but
    // its exact instruction span is already a table-shape certificate.  Claim
    // that shape before the budgeted occurrence scan: exhaustion must preserve
    // this branch opaquely rather than turn it into a callback.  A completed
    // scan still requires the precise LowOp input below, so an unrelated field
    // or callback in the same function cannot acquire the semantic marker.
    // This lookup is required to claim the exact negative shape, so it cannot
    // run on the user-controlled nested proof balance: budget zero must still
    // identify the affected branch.  Debit the existing function-scoped
    // incomplete-marker bookkeeping account before touching the ordered set.
    // Its exhaustion is already function-level fail-closed, avoiding both an
    // unmetered lookup and a shape-less tail-call conversion without opening
    // a second function-scoped work allowance.
    bool HasAdditionalField = false;
    const std::optional<va_t> Field =
        lookupAmbiguousI386GOTOFFField(Add.Addr, End, HasAdditionalField);
    if (!Field)
      return false;
    const bool PriorShapeClaimed = I386GOTOFFProposalShapeClaimed;
    I386GOTOFFProposalShapeClaimed = true;
    if (HasAdditionalField) {
      I386GOTOFFProposalEvidenceIncomplete = true;
      return false;
    }
    if (!consumeI386GOTOFFProposalEvidence(
            RelocatedInstructionScalarOperandOccurrences.size()))
      return false;

    const RelocatedInstructionScalarOperandOccurrence *Ambiguous = nullptr;
    for (const RelocatedInstructionScalarOperandOccurrence &Occurrence :
         RelocatedInstructionScalarOperandOccurrences) {
      if (Occurrence.Kind != RelocatedInstructionScalarOperandOccurrence::
                                 OperandKind::I386ELFAmbiguousGOTOFF ||
          Occurrence.InstructionAddr != Add.Addr ||
          Occurrence.OpSeq != Add.Seq || Occurrence.FieldVA != *Field ||
          Occurrence.Width != 4 || Occurrence.InputIndex != ConstantSide ||
          Occurrence.EncodedValue != static_cast<uint32_t>(Constant.Offset) ||
          Occurrence.Opcode != Add.Opcode ||
          Occurrence.OutputWitness != Add.Output)
        continue;
      if (Ambiguous) {
        I386GOTOFFProposalEvidenceIncomplete = true;
        return false;
      }
      Ambiguous = &Occurrence;
    }
    if (!Ambiguous) {
      I386GOTOFFProposalShapeClaimed = PriorShapeClaimed;
      return false;
    }
    if (!consumeI386GOTOFFProposalEvidence(CurrentImg->Segments.size()))
      return false;
    const uint8_t *EncodedBytes = CurrentImg->readVA(Ambiguous->FieldVA, 4);
    uint32_t Encoded = 0;
    if (!EncodedBytes) {
      I386GOTOFFProposalEvidenceIncomplete = true;
      return false;
    }
    std::memcpy(&Encoded, EncodedBytes, sizeof(Encoded));
    if (Encoded != static_cast<uint32_t>(Ambiguous->EncodedValue)) {
      I386GOTOFFProposalEvidenceIncomplete = true;
      return false;
    }
    if (ActiveJumpTableCandidateAddr == InvalidVA) {
      I386GOTOFFProposalEvidenceIncomplete = true;
      return false;
    }
    const I386GOTOFFAmbiguityReplayKey ReplayKey =
        std::make_tuple(ActiveJumpTableCandidateAddr, Add.Addr, Add.Seq,
                        ConstantSide, static_cast<va_t>(Encoded));
    constexpr size_t ReplayKeyWork = 5;
    auto PrepayKeySetInsert = [&](const auto &Set) {
      const size_t Lookup = orderedSetLookupWork(Set.size());
      if (Lookup > std::numeric_limits<size_t>::max() / ReplayKeyWork)
        return consumeI386GOTOFFProposalEvidence(
            std::numeric_limits<size_t>::max());
      return consumeI386GOTOFFProposalEvidence(ReplayKeyWork * Lookup) &&
             consumeI386GOTOFFProposalEvidence(ReplayKeyWork) &&
             consumeI386GOTOFFProposalEvidence(1);
    };
    if (!PrepayKeySetInsert(StageReplayedI386GOTPCKeys) ||
        !PrepayKeySetInsert(CurrentI386GOTOFFAmbiguityKeys))
      return false;
    StageReplayedI386GOTPCKeys.insert(ReplayKey);
    CurrentI386GOTOFFAmbiguityKeys.insert(ReplayKey);
    I386GOTOFFAmbiguousModelReach = true;
    return false;
  }

  unsigned InstructionDataFields = 0;
  const RelocatedAddressField *InstructionField = nullptr;
  va_t InstructionFieldVA = InvalidVA;
  auto DataField = CurrentImg->DataAddressRelocOperands.lower_bound(Add.Addr);
  for (; DataField != CurrentImg->DataAddressRelocOperands.end() &&
         DataField->first < End;
       ++DataField) {
    ++InstructionDataFields;
    InstructionField = &DataField->second;
    InstructionFieldVA = DataField->first;
  }
  if (InstructionDataFields != 1 || !InstructionField ||
      InstructionField->Kind != RelocatedAddressFieldKind::I386ELFGOTOFF)
    return false;

  unsigned MatchingInputs = 0;
  int MatchingSide = -1;
  for (uint8_t Input = 0; Input < Add.NumInputs; ++Input)
    if (Add.Inputs[Input].isConst() &&
        Add.Inputs[Input].Size == Constant.Size &&
        Add.Inputs[Input].Offset == Constant.Offset &&
        Add.Inputs[Input].Provenance == Constant.Provenance &&
        Add.Inputs[Input].AddressOwnerVA == Constant.AddressOwnerVA) {
      ++MatchingInputs;
      MatchingSide = Input;
    }
  if (MatchingInputs != 1 || MatchingSide != ConstantSide)
    return false;

  const RelocatedInstructionAddressOccurrence *Exact = nullptr;
  for (const RelocatedInstructionAddressOccurrence &Occurrence :
       RelocatedInstructionAddressOccurrences) {
    if (Occurrence.InstructionAddr != Add.Addr || Occurrence.OpSeq != Add.Seq ||
        Occurrence.FieldVA < Add.Addr || Occurrence.FieldVA >= End ||
        Occurrence.Width != 4 || Occurrence.TargetVA != Constant.Offset ||
        Occurrence.TargetOwnerVA != Constant.AddressOwnerVA ||
        Occurrence.Provenance != ConstantAddressProvenance::DataAddress ||
        Occurrence.PCRelativeFromInstructionEnd || Occurrence.DefinesOutput ||
        Occurrence.OutputMayDepend || Occurrence.InputIndex != ConstantSide ||
        Occurrence.FieldVA != InstructionFieldVA)
      continue;
    const auto Field =
        CurrentImg->DataAddressRelocOperands.find(Occurrence.FieldVA);
    if (Field == CurrentImg->DataAddressRelocOperands.end() ||
        Field->second.Width != Occurrence.Width ||
        Field->second.TargetVA != Occurrence.TargetVA ||
        Field->second.TargetOwnerVA != Occurrence.TargetOwnerVA ||
        Field->second.PCRelativeFromInstructionEnd ||
        Field->second.Kind != RelocatedAddressFieldKind::I386ELFGOTOFF ||
        !CurrentImg->relocatedI386GOTOFFTargetBelongsToOwner(
            Field->second.TargetVA, Field->second.TargetOwnerVA))
      continue;
    if (Exact)
      return false;
    Exact = &Occurrence;
  }
  return Exact != nullptr;
}

std::optional<va_t>
CFGBuilder::jumpReadsOwnLabelsThroughI386GOTOFF(const InsnRecord &Rec) const {
  if (!CurrentImg || CurrentImg->Arch != Arch::X86 || !CurrentImg->isELF() ||
      CurrentImg->getPointerSize() != 4 || !AuthoritativeCurrentFuncRange)
    return std::nullopt;
  const BinaryImage &Img = *CurrentImg;
  constexpr uint16_t PointerSize = 4;

  // The end of the jump's own block, up to the jump: every execution of the
  // jump runs these operations in order, so a definition found among them is
  // the one the jump uses.  A definition before the window is not looked for.
  auto Leader = BlockStarts.upper_bound(Rec.Addr);
  if (Leader == BlockStarts.begin())
    return std::nullopt;
  --Leader;
  std::vector<const InsnRecord *> Window;
  size_t OpCount = 0;
  for (auto It = Insns.upper_bound(Rec.Addr);
       It != Insns.begin() && std::prev(It)->first >= *Leader;) {
    --It;
    const size_t InsnOps = It->second.Ops.size();
    if (OpCount + InsnOps > static_cast<size_t>(limits::kMaxPathEmulationOps))
      break;
    if (It->second.IsInstructionGuard ||
        !consumeIncompleteBranchMarkerEvidence(InsnOps + 1))
      return std::nullopt;
    Window.push_back(&It->second);
    OpCount += InsnOps;
  }
  std::vector<LowOp> Ops;
  Ops.reserve(OpCount);
  for (auto Insn = Window.rbegin(); Insn != Window.rend(); ++Insn)
    Ops.insert(Ops.end(), (*Insn)->Ops.begin(), (*Insn)->Ops.end());
  if (Ops.empty() || Ops.back().Opcode != NdOp::INDIR_BR ||
      Ops.back().NumInputs < 1)
    return std::nullopt;

  // Whether the code-pointer slots at Table start with labels inside this
  // function.  A word that names another function's entry, or this one's, is
  // a callable address and proves nothing here.
  auto HoldsOwnLabels = [&](va_t Table) {
    for (uint32_t Slot = 0; Slot < limits::kMinJumpTableEntries; ++Slot) {
      if (Table > InvalidVA - uint64_t{Slot} * PointerSize)
        return false;
      const va_t SlotVA = Table + uint64_t{Slot} * PointerSize;
      const uint8_t *Bytes = Img.CodePtrRelocSlots.count(SlotVA)
                                 ? Img.readVA(SlotVA, PointerSize)
                                 : nullptr;
      if (!Bytes)
        return false;
      const va_t Target = normalizeCodeAddress(
          readPtr(Bytes, /*Is64=*/false, archLittleEndian(Img.Arch)), Img.Arch,
          Img.Mode);
      if (Target <= AuthoritativeCurrentFuncRange->first ||
          Target >= AuthoritativeCurrentFuncRange->second ||
          Img.hasFunctionSymbolAt(Target, ExecutableCodeOwners) ||
          !isOwnedInteriorTarget(Img, Target))
        return false;
    }
    return true;
  };

  // Follow the jump's target back through copies and the add of the GOT base
  // to the LOAD that read it.  Only a definition of the whole value counts.
  struct Pending {
    int From;
    NdVar Value;
    int Depth;
  };
  llvm::SmallVector<Pending, 4> Worklist{
      {static_cast<int>(Ops.size()) - 2, Ops.back().Inputs[0], 0}};
  while (!Worklist.empty()) {
    const Pending Current = Worklist.pop_back_val();
    if (Current.Depth >= limits::kMaxQuasiCopyDepth ||
        (!Current.Value.isReg() && !Current.Value.isTemp()))
      continue;
    const int DefIdx = reachingDefIdx(Ops, Current.From, Current.Value);
    if (DefIdx < 0 || Ops[DefIdx].Output.Size != Current.Value.Size)
      continue;
    const LowOp &Def = Ops[DefIdx];
    if (Def.Opcode == NdOp::COPY && Def.NumInputs >= 1) {
      Worklist.push_back({DefIdx - 1, Def.Inputs[0], Current.Depth + 1});
      continue;
    }
    if (Def.Opcode == NdOp::INT_ADD && Def.NumInputs >= 2) {
      Worklist.push_back({DefIdx - 1, Def.Inputs[0], Current.Depth + 1});
      Worklist.push_back({DefIdx - 1, Def.Inputs[1], Current.Depth + 1});
      continue;
    }
    if (Def.Opcode != NdOp::LOAD || Def.NumInputs < 1 ||
        Def.Output.Size != PointerSize)
      continue;
    const NdVar &Address = Def.NumInputs >= 2 ? Def.Inputs[1] : Def.Inputs[0];
    if (!Address.isReg() && !Address.isTemp())
      continue;
    const int AddIdx =
        jumpTableAddressDef(Ops, DefIdx - 1, Address, PointerSize);
    if (AddIdx < 0 || Ops[AddIdx].Opcode != NdOp::INT_ADD ||
        Ops[AddIdx].NumInputs < 2)
      continue;
    for (int Side = 0; Side < 2; ++Side) {
      // Only a field one relocation names is asked about: the multiply
      // relocated ones keep their own bookkeeping in isExactI386GOTOFFInput.
      const NdVar &Displacement = Ops[AddIdx].Inputs[Side];
      if (Displacement.isConst() && Displacement.Size == PointerSize &&
          Displacement.Provenance == ConstantAddressProvenance::DataAddress &&
          Displacement.AddressOwnerVA != InvalidVA &&
          isExactI386GOTOFFInput(Ops[AddIdx], Side) &&
          HoldsOwnLabels(static_cast<va_t>(Displacement.Offset)))
        return static_cast<va_t>(Displacement.Offset);
    }
  }
  return std::nullopt;
}

bool CFGBuilder::exactI386ModelZeroReaches(const LowOp &Use, int BaseSide,
                                           va_t TableBase) const {
  // Reaching a relocation-authenticated model is a complete-CFG proof even
  // when the exact query is served from this stage's cache.  Preserve that
  // publication contract on cache hits so a sibling dispatch cannot be
  // mislabeled as independent of the final proof graph.
  RequestedCompleteJumpTableProof = true;
  if (!CurrentImg || CurrentImg->Arch != Arch::X86 || !CurrentImg->isELF() ||
      CurrentImg->getPointerSize() != 4 || BaseSide < 0 ||
      BaseSide >= Use.NumInputs || Use.Inputs[BaseSide].Size != 4)
    return false;
  // Both callers have already authenticated the outer R_386_GOTOFF field and
  // a scaled table-load shape.  Record that exact branch identity before any
  // model inventory or graph budget is consumed; an unfinished proof is
  // resource-incomplete, not evidence that the branch is a callback.
  I386GOTOFFProposalShapeClaimed = true;
  if (I386GOTModelEvidenceIncomplete) {
    I386GOTOFFProposalEvidenceIncomplete = true;
    return false;
  }
  auto OrderedLookupWork = [](size_t Count) {
    size_t Work = 1;
    for (size_t N = Count; N > 1; N = N / 2 + N % 2)
      ++Work;
    return Work;
  };
  auto ConsumeProduct = [&](size_t Count, size_t Cost) {
    if (Count != 0 && Cost > std::numeric_limits<size_t>::max() / Count)
      return consumeI386GOTOFFProposalEvidence(
          std::numeric_limits<size_t>::max());
    return consumeI386GOTOFFProposalEvidence(Count * Cost);
  };
  auto AccumulateProduct = [&](size_t &Total, size_t Count, size_t Cost) {
    const size_t Max = std::numeric_limits<size_t>::max();
    if (Count != 0 && Cost > Max / Count)
      return false;
    const size_t Product = Count * Cost;
    if (Product > Max - Total)
      return false;
    Total += Product;
    return true;
  };
  if (!consumeI386GOTOFFProposalEvidence(
          RelocatedInstructionScalarModelOccurrences.size()))
    return false;
  std::vector<JumpTableValueOccurrence> Alternatives;
  using ModelOutputIdentity =
      std::tuple<va_t, int, uint8_t, uint64_t, uint16_t, uint8_t, uint64_t>;
  constexpr size_t ModelOutputKeyWork = 7;
  std::set<ModelOutputIdentity> SeenModelOutputs;
  std::set<ModelOutputIdentity> DuplicateModelOutputs;
  std::vector<ModelOutputIdentity> AlternativeIdentities;
  std::vector<JumpTableValueOccurrence> DuplicateAlternatives;
  const size_t ModelCount = RelocatedInstructionScalarModelOccurrences.size();
  // Three bounded vectors: capacity initialization, element writes/moves, and
  // eventual destruction are all charged before the first push.
  if (!ConsumeProduct(ModelCount, 6))
    return false;
  Alternatives.reserve(ModelCount);
  AlternativeIdentities.reserve(ModelCount);
  DuplicateAlternatives.reserve(ModelCount);
  for (const RelocatedInstructionScalarModelOccurrence &Model :
       RelocatedInstructionScalarModelOccurrences) {
    if (Model.Model != RelocatedInstructionScalarModelOccurrence::ModelKind::
                           I386ELFGOTBaseZero ||
        Model.Width != 4 || Model.OutputWitness.Size != 4 ||
        (!Model.OutputWitness.isReg() && !Model.OutputWitness.isTemp()))
      continue;
    if (!consumeI386GOTOFFProposalEvidence(OrderedLookupWork(Insns.size())))
      return false;
    const auto ModelInsn = Insns.find(Model.InstructionAddr);
    if (ModelInsn == Insns.end() || ModelInsn->second.IsInstructionGuard ||
        ModelInsn->second.Size == 0 ||
        ModelInsn->second.Size > InvalidVA - Model.InstructionAddr ||
        Model.FieldVA < Model.InstructionAddr ||
        Model.FieldVA >= Model.InstructionAddr + ModelInsn->second.Size)
      continue;
    if (!consumeI386GOTOFFProposalEvidence(
            OrderedLookupWork(CurrentImg->I386GOTPCFields.size())))
      return false;
    if (!CurrentImg->I386GOTPCFields.count(Model.FieldVA))
      continue;
    if (!consumeI386GOTOFFProposalEvidence(ModelInsn->second.Ops.size()))
      return false;
    const LowOp *ExactOp = nullptr;
    for (const LowOp &Op : ModelInsn->second.Ops)
      if (Op.Addr == Model.InstructionAddr && Op.Seq == Model.OpSeq &&
          Op.Opcode == Model.OutputOpcode && Op.Output == Model.OutputWitness) {
        if (ExactOp) {
          ExactOp = nullptr;
          break;
        }
        ExactOp = &Op;
      }
    if (!ExactOp)
      continue;
    const ModelOutputIdentity Identity =
        std::make_tuple(Model.InstructionAddr, Model.OpSeq,
                        static_cast<uint8_t>(Model.OutputWitness.Space),
                        Model.OutputWitness.Offset, Model.OutputWitness.Size,
                        static_cast<uint8_t>(Model.OutputWitness.Provenance),
                        Model.OutputWitness.AddressOwnerVA);
    if (!ConsumeProduct(ModelOutputKeyWork,
                        OrderedLookupWork(SeenModelOutputs.size())) ||
        !ConsumeProduct(ModelOutputKeyWork, 2) ||
        !consumeI386GOTOFFProposalEvidence(1))
      return false;
    if (!SeenModelOutputs.insert(Identity).second) {
      if (!ConsumeProduct(ModelOutputKeyWork,
                          OrderedLookupWork(DuplicateModelOutputs.size())) ||
          !ConsumeProduct(ModelOutputKeyWork, 2) ||
          !consumeI386GOTOFFProposalEvidence(1))
        return false;
      if (DuplicateModelOutputs.insert(Identity).second) {
        // Duplicate model claims are negative alternatives only for a branch
        // whose selected base may actually depend on this exact output.  A
        // function-global duplicate must not preserve unrelated GOTOFF-shaped
        // siblings.
        DuplicateAlternatives.push_back({Model.OutputWitness,
                                         Model.InstructionAddr, Model.OpSeq,
                                         /*DefinedAtPoint=*/true});
      }
      continue;
    }
    Alternatives.push_back({Model.OutputWitness, Model.InstructionAddr,
                            Model.OpSeq, /*DefinedAtPoint=*/true});
    AlternativeIdentities.push_back(Identity);
  }

  if (!DuplicateModelOutputs.empty()) {
    const size_t Lookup = OrderedLookupWork(DuplicateModelOutputs.size());
    if (!ConsumeProduct(Alternatives.size(), 3) ||
        !ConsumeProduct(Alternatives.size(), ModelOutputKeyWork * Lookup))
      return false;
    std::vector<JumpTableValueOccurrence> UniqueAlternatives;
    UniqueAlternatives.reserve(Alternatives.size());
    for (size_t I = 0; I < Alternatives.size(); ++I)
      if (!DuplicateModelOutputs.count(AlternativeIdentities[I]))
        UniqueAlternatives.push_back(std::move(Alternatives[I]));
    Alternatives.swap(UniqueAlternatives);
  }

  // A multiply-owned GOTPC field is intentionally absent from the completed
  // scalar-model inventory.  Keep its decoded output as a negative witness so
  // an exact GOTOFF consumer can distinguish "no model reaches here" from
  // "the reaching model field is ambiguous".  This remains occurrence-local:
  // an unrelated ambiguous field elsewhere in the function does not preserve
  // this branch unless the whole-CFG MayDepend query below connects it to the
  // selected base input.
  if (!consumeI386GOTOFFProposalEvidence(
          RelocatedInstructionScalarOperandOccurrences.size()))
    return false;
  std::vector<JumpTableValueOccurrence> AmbiguousAlternatives;
  const size_t OperandCount =
      RelocatedInstructionScalarOperandOccurrences.size();
  if (!ConsumeProduct(OperandCount, 2))
    return false;
  AmbiguousAlternatives.reserve(OperandCount);
  std::set<ModelOutputIdentity> SeenAmbiguousOutputs;
  for (const RelocatedInstructionScalarOperandOccurrence &Operand :
       RelocatedInstructionScalarOperandOccurrences) {
    if (Operand.Kind != RelocatedInstructionScalarOperandOccurrence::
                            OperandKind::I386ELFGOTPC ||
        Operand.Width != 4 || Operand.InputIndex >= 2 ||
        Operand.Opcode != NdOp::INT_ADD || Operand.OutputWitness.Size != 4 ||
        (!Operand.OutputWitness.isReg() && !Operand.OutputWitness.isTemp()))
      continue;
    if (!consumeI386GOTOFFProposalEvidence(
            OrderedLookupWork(CurrentImg->AmbiguousI386GOTPCFields.size())))
      return false;
    if (!CurrentImg->AmbiguousI386GOTPCFields.count(Operand.FieldVA))
      continue;
    if (!consumeI386GOTOFFProposalEvidence(OrderedLookupWork(Insns.size())))
      return false;
    const auto OperandInsn = Insns.find(Operand.InstructionAddr);
    if (OperandInsn == Insns.end() || OperandInsn->second.IsInstructionGuard ||
        OperandInsn->second.Size == 0 ||
        OperandInsn->second.Size > InvalidVA - Operand.InstructionAddr ||
        Operand.FieldVA < Operand.InstructionAddr ||
        Operand.FieldVA >= Operand.InstructionAddr + OperandInsn->second.Size)
      continue;
    const uint8_t *EncodedBytes = CurrentImg->readVA(Operand.FieldVA, 4);
    uint32_t Encoded = 0;
    if (!EncodedBytes)
      continue;
    std::memcpy(&Encoded, EncodedBytes, sizeof(Encoded));
    if (Encoded != static_cast<uint32_t>(Operand.EncodedValue))
      continue;
    if (!consumeI386GOTOFFProposalEvidence(OperandInsn->second.Ops.size()))
      return false;

    const LowOp *ExactOp = nullptr;
    for (const LowOp &Op : OperandInsn->second.Ops)
      if (Op.Addr == Operand.InstructionAddr && Op.Seq == Operand.OpSeq &&
          Op.Opcode == Operand.Opcode && Op.Output == Operand.OutputWitness) {
        if (ExactOp) {
          ExactOp = nullptr;
          break;
        }
        ExactOp = &Op;
      }
    if (!ExactOp || Operand.InputIndex >= ExactOp->NumInputs ||
        !ExactOp->Inputs[Operand.InputIndex].isConst() ||
        ExactOp->Inputs[Operand.InputIndex].Size != 4 ||
        ExactOp->Inputs[Operand.InputIndex].Provenance !=
            ConstantAddressProvenance::Scalar ||
        static_cast<uint32_t>(ExactOp->Inputs[Operand.InputIndex].Offset) !=
            Encoded)
      continue;
    const ModelOutputIdentity Identity = std::make_tuple(
        Operand.InstructionAddr, Operand.OpSeq,
        static_cast<uint8_t>(Operand.OutputWitness.Space),
        Operand.OutputWitness.Offset, Operand.OutputWitness.Size,
        static_cast<uint8_t>(Operand.OutputWitness.Provenance),
        Operand.OutputWitness.AddressOwnerVA);
    if (!ConsumeProduct(ModelOutputKeyWork,
                        OrderedLookupWork(SeenAmbiguousOutputs.size())) ||
        !ConsumeProduct(ModelOutputKeyWork, 2) ||
        !consumeI386GOTOFFProposalEvidence(1))
      return false;
    if (!SeenAmbiguousOutputs.insert(Identity).second)
      continue;
    AmbiguousAlternatives.push_back({Operand.OutputWitness,
                                     Operand.InstructionAddr, Operand.OpSeq,
                                     /*DefinedAtPoint=*/true});
  }
  if (!DuplicateAlternatives.empty()) {
    if (DuplicateAlternatives.size() >
        std::numeric_limits<size_t>::max() - AmbiguousAlternatives.size())
      return false;
    const size_t CombinedAlternatives =
        AmbiguousAlternatives.size() + DuplicateAlternatives.size();
    if (!ConsumeProduct(CombinedAlternatives, 2))
      return false;
    AmbiguousAlternatives.reserve(CombinedAlternatives);
    std::move(DuplicateAlternatives.begin(), DuplicateAlternatives.end(),
              std::back_inserter(AmbiguousAlternatives));
  }
  if (Alternatives.empty() && AmbiguousAlternatives.empty())
    return false;

  // A peeled/loop-body pair can dispatch through the same GOTOFF table.  On
  // the first multistage pass, relocation targets are independent CFG roots;
  // after the peeled dispatch is published those roots feed the loop-body
  // use and obscure an otherwise unchanged GOT register.  Break that
  // candidate-local cycle only when the exact GOTOFF field names a complete,
  // owner-bounded run of code-pointer relocations.  This is proposal evidence
  // only: resolveJumpTable later narrows storage to the authenticated runtime
  // domain, audits independent consumers, restores every retained root, and
  // replays both the index and address-role certificates before publication.
  std::optional<std::set<va_t>> SavedProofRoots;
  if (ActiveJumpTableProofRoots) {
    // Copy traversal, destination nodes, and eventual local destruction.
    if (!ConsumeProduct(ActiveJumpTableProofRoots->size(), 3))
      return false;
    SavedProofRoots = *ActiveJumpTableProofRoots;
  }
  auto RestoreProofRoots = [&]() {
    ActiveJumpTableProofRoots = std::move(SavedProofRoots);
  };
  if (!ActiveJumpTableProofRoots) {
    const auto ProposalRootKey = detail::makeI386GOTOFFProposalRootCacheKey(
        ActiveJumpTableCandidateAddr, TableBase,
        ActiveJumpTableCandidateDependencyRank, ActiveJumpTableConsumerAudit);
    constexpr size_t ProposalRootKeyWork =
        std::tuple_size_v<detail::I386GOTOFFProposalRootCacheKey>;
    if (!ConsumeProduct(ProposalRootKeyWork,
                        OrderedLookupWork(I386GOTOFFProposalRootCache.size())))
      return false;
    auto Cached = I386GOTOFFProposalRootCache.find(ProposalRootKey);
    if (Cached == I386GOTOFFProposalRootCache.end()) {
      std::optional<std::set<va_t>> ProposalRoots;
      const uint32_t PointerSize = CurrentImg->getPointerSize();
      uint32_t Run = 0;
      va_t SlotVA = TableBase;
      bool RunAnalysisComplete = true;
      while (Run < limits::kMaxJumpTableEntries) {
        if (!consumeI386GOTOFFProposalEvidence()) {
          RunAnalysisComplete = false;
          break;
        }
        if (!consumeI386GOTOFFProposalEvidence(
                OrderedLookupWork(CurrentImg->CodePtrRelocSlots.size()))) {
          RunAnalysisComplete = false;
          break;
        }
        if (!CurrentImg->CodePtrRelocSlots.count(SlotVA))
          break;
        ++Run;
        if (PointerSize > InvalidVA - SlotVA)
          break;
        SlotVA += PointerSize;
      }
      if (!RunAnalysisComplete)
        return false;
      // A sized symbol at this base is a tighter object than a concatenated
      // CodePtr run in a shared .rodata section.  Cap before the next-anchor
      // walk so an adjacent sibling table is not paid as this candidate's
      // storage.
      if (!consumeI386GOTOFFProposalEvidence(CurrentImg->Symbols.size()))
        return false;
      const uint64_t CandidateObjectSize =
          CurrentImg->dataObjectSizeAt(TableBase);
      if (CandidateObjectSize != 0 && PointerSize != 0 &&
          CandidateObjectSize % PointerSize == 0) {
        const uint64_t SizedSlots = CandidateObjectSize / PointerSize;
        if (SizedSlots >= limits::kMinJumpTableEntries && SizedSlots < Run &&
            SizedSlots <= limits::kMaxJumpTableEntries)
          Run = static_cast<uint32_t>(SizedSlots);
      }

      if (Run >= limits::kMinJumpTableEntries) {
        const size_t AddressOccurrenceCount =
            RelocatedInstructionAddressOccurrences.size();
        const size_t RelAnchorCount = CurrentImg->RelCodeTableAnchors.size();
        const size_t DataFieldCount =
            CurrentImg->DataAddressRelocOperands.size();
        if (AddressOccurrenceCount >
                std::numeric_limits<size_t>::max() - RelAnchorCount ||
            AddressOccurrenceCount + RelAnchorCount >
                std::numeric_limits<size_t>::max() - DataFieldCount)
          return consumeI386GOTOFFProposalEvidence(
                     std::numeric_limits<size_t>::max()),
                 false;
        const size_t AnchorUpper =
            AddressOccurrenceCount + RelAnchorCount + DataFieldCount;
        // currentRelocatedInstructionTableAnchors performs three ordered
        // membership lookups per occurrence and may retain one set node.  Pay
        // the maximum result allocation/destruction before construction.
        const size_t CurrentAnchorPerOccurrence =
            OrderedLookupWork(PublishedReachableInsns.size()) +
            OrderedLookupWork(CurrentImg->RelCodeRelocSlots.size()) +
            OrderedLookupWork(CurrentImg->CodePtrRelocSlots.size()) +
            OrderedLookupWork(AddressOccurrenceCount) + 3;
        if (!ConsumeProduct(AddressOccurrenceCount, CurrentAnchorPerOccurrence))
          return false;

        // boundCodePtrRunByNextAnchor copies/merges the complete anchor
        // universe, audits every relocation field's executable owner and then
        // walks the ordered suffix looking for the next code-pointer slot.
        // The ELF owner classifier's worst case scans the segment/section,
        // import-range, known-code and symbol inventories.  This conservative
        // prepayment happens before either helper allocates a node.
        size_t OwnerQueryWork = 1;
        if (!AccumulateProduct(OwnerQueryWork, 3,
                               CurrentImg->Segments.size()) ||
            !AccumulateProduct(OwnerQueryWork, 2,
                               CurrentImg->Sections.size()) ||
            !AccumulateProduct(
                OwnerQueryWork, 2,
                OrderedLookupWork(CurrentImg->ImportStubIndices.size())) ||
            !AccumulateProduct(OwnerQueryWork, 2,
                               CurrentImg->ImportStubRanges.size()) ||
            !AccumulateProduct(
                OwnerQueryWork, 3,
                OrderedLookupWork(CurrentImg->RuntimeFunctionAddrs.size())) ||
            !AccumulateProduct(
                OwnerQueryWork, 1,
                OrderedLookupWork(
                    CurrentImg->VerifiedFunctionEntries.size())) ||
            !AccumulateProduct(OwnerQueryWork, 1,
                               CurrentImg->KnownCodeRanges.size()) ||
            !AccumulateProduct(OwnerQueryWork, 1, CurrentImg->Symbols.size()))
          return consumeI386GOTOFFProposalEvidence(
                     std::numeric_limits<size_t>::max()),
                 false;
        const size_t AnchorLookup = OrderedLookupWork(AnchorUpper);
        if (!ConsumeProduct(RelAnchorCount, AnchorLookup + 3) ||
            !ConsumeProduct(AddressOccurrenceCount, AnchorLookup + 3) ||
            !ConsumeProduct(DataFieldCount,
                            OwnerQueryWork + AnchorLookup + 4) ||
            !consumeI386GOTOFFProposalEvidence(AnchorLookup) ||
            !ConsumeProduct(
                AnchorUpper,
                OrderedLookupWork(CurrentImg->CodePtrRelocSlots.size()) + 1))
          return false;
        const std::set<va_t> DecodedAnchors =
            currentRelocatedInstructionTableAnchors(*CurrentImg);
        Run = boundCodePtrRunByNextAnchor(*CurrentImg, TableBase, PointerSize,
                                          Run, DecodedAnchors);

        // codePtrRelocRunHasExactBoundary first resolves the mapped owner,
        // then checks both anchor sets and finally scans all data fields.  Its
        // complete work is prepaid independently of the boolean result.
        size_t OwnerEndWork = 1;
        if (!AccumulateProduct(OwnerEndWork, 2, CurrentImg->Segments.size()) ||
            !AccumulateProduct(OwnerEndWork, 2, CurrentImg->Sections.size()))
          return consumeI386GOTOFFProposalEvidence(
                     std::numeric_limits<size_t>::max()),
                 false;
        if (!consumeI386GOTOFFProposalEvidence(OwnerEndWork) ||
            !consumeI386GOTOFFProposalEvidence(
                OrderedLookupWork(CurrentImg->RelCodeTableAnchors.size())) ||
            !consumeI386GOTOFFProposalEvidence(
                OrderedLookupWork(DecodedAnchors.size())) ||
            !ConsumeProduct(DataFieldCount, OwnerQueryWork + 1))
          return false;
        auto CodePtrRunNaturallyEnds = [&](va_t Base, uint32_t Slots) {
          if (Slots < limits::kMinJumpTableEntries ||
              Slots >= limits::kMaxJumpTableEntries || PointerSize == 0 ||
              PointerSize > InvalidVA - Base ||
              uint64_t(Slots) > (InvalidVA - Base) / PointerSize)
            return false;
          return !CurrentImg->CodePtrRelocSlots.count(Base + uint64_t(Slots) *
                                                                 PointerSize);
        };
        auto ExactGOTOFFCodePtrRun = [&](va_t Base, uint32_t Slots,
                                         uint64_t ObjectSize) {
          if (Slots < limits::kMinJumpTableEntries)
            return false;
          if (ObjectSize != 0) {
            // A sized symbol is the object identity.  An over-size or
            // misaligned symbol must not fall back to an interior reloc-run
            // or section-end boundary.
            return PointerSize != 0 && ObjectSize % PointerSize == 0 &&
                   ObjectSize / PointerSize == Slots &&
                   ObjectSize <= InvalidVA - Base;
          }
          if (codePtrRelocRunHasExactBoundary(*CurrentImg, Base, PointerSize,
                                              Slots, DecodedAnchors))
            return true;
          return CodePtrRunNaturallyEnds(Base, Slots);
        };
        if (!consumeI386GOTOFFProposalEvidence(
                OrderedLookupWork(CurrentImg->CodePtrRelocSlots.size())))
          return false;
        if (!ExactGOTOFFCodePtrRun(TableBase, Run, CandidateObjectSize)) {
          if (I386GOTOFFProposalEvidenceIncomplete)
            return false;
          Run = 0;
        }

        if (Run >= limits::kMinJumpTableEntries) {
          // Clang i386 PIC forcepeel emits two adjacent GOTOFF tables.  Case
          // labels of the sibling remain independent CFG roots until that
          // table publishes, re-enter the loop without the get-PC seed, and
          // an unpublished INDIR_BR then pollutes the peeled dispatch's GOT
          // proof.  Include every exact-bounded GOTOFF CodePtr run named by
          // this function so jumpTableProofRoots can suppress the family.
          // This is proposal-root evidence only: publication still owns just
          // the candidate's authenticated runtime domain.
          struct SiblingGOTOFFRun {
            va_t Base = 0;
            uint32_t Slots = 0;
          };
          std::vector<SiblingGOTOFFRun> SiblingRuns;
          const std::pair<va_t, va_t> *FuncRange = nullptr;
          if (AuthoritativeCurrentFuncRange)
            FuncRange = &*AuthoritativeCurrentFuncRange;
          else if (CurrentFuncRange)
            FuncRange = &*CurrentFuncRange;
          // A rejected guarded group already had a transactional chance to
          // suppress every owner slot.  Reusing sibling tables as extra
          // proof-root storage would let one valid member publish after a
          // sibling's stale guard failed the joint proof.
          if (FuncRange && !GuardedGroupRejected) {
            if (!consumeI386GOTOFFProposalEvidence(
                    OrderedLookupWork(DataFieldCount) + 1) ||
                !consumeI386GOTOFFProposalEvidence(OwnerEndWork))
              return false;
            const std::optional<va_t> CandidateOwnerEnd =
                CurrentImg->mappedObjectOwnerEnd(TableBase);
            std::set<va_t> SiblingBases;
            for (auto FieldIt =
                     CurrentImg->DataAddressRelocOperands.lower_bound(
                         FuncRange->first);
                 FieldIt != CurrentImg->DataAddressRelocOperands.end() &&
                 FieldIt->first < FuncRange->second;
                 ++FieldIt) {
              const auto &Field = FieldIt->second;
              if (Field.Kind != RelocatedAddressFieldKind::I386ELFGOTOFF ||
                  Field.Width != PointerSize ||
                  Field.PCRelativeFromInstructionEnd ||
                  Field.TargetVA == InvalidVA || Field.TargetVA == TableBase)
                continue;
              if (!consumeI386GOTOFFProposalEvidence(
                      OrderedLookupWork(CurrentImg->CodePtrRelocSlots.size())))
                return false;
              if (!CurrentImg->CodePtrRelocSlots.count(Field.TargetVA))
                continue;
              if (!consumeI386GOTOFFProposalEvidence(OwnerEndWork))
                return false;
              if (CurrentImg->mappedObjectOwnerEnd(Field.TargetVA) !=
                  CandidateOwnerEnd)
                continue;
              if (!ConsumeProduct(1,
                                  OrderedLookupWork(SiblingBases.size()) + 2))
                return false;
              SiblingBases.insert(Field.TargetVA);
            }
            // An unnamed CodePtr object in the same section is not a sibling
            // table.  Suppressing through it would drop an independent
            // relocation root that the guarded-group owner proof refuses.
            if (!SiblingBases.empty()) {
              if (!ConsumeProduct(DataFieldCount, 2) ||
                  !consumeI386GOTOFFProposalEvidence(
                      CurrentImg->Symbols.size()))
                return false;
              std::set<va_t> ImageGOTOFFTargets;
              for (const auto &[FieldVA, Field] :
                   CurrentImg->DataAddressRelocOperands) {
                (void)FieldVA;
                if (Field.Kind != RelocatedAddressFieldKind::I386ELFGOTOFF ||
                    Field.Width != PointerSize ||
                    Field.PCRelativeFromInstructionEnd ||
                    Field.TargetVA == InvalidVA)
                  continue;
                if (!ConsumeProduct(
                        1, OrderedLookupWork(ImageGOTOFFTargets.size()) + 2))
                  return false;
                ImageGOTOFFTargets.insert(Field.TargetVA);
              }
              if (const Section *TableSection =
                      CurrentImg->getSectionFor(TableBase);
                  TableSection &&
                  TableSection->Size <= InvalidVA - TableSection->VA) {
                const va_t SectionEnd = TableSection->VA + TableSection->Size;
                for (const auto &Symbol : CurrentImg->Symbols) {
                  if (Symbol.IsFunc || Symbol.Size == 0 ||
                      Symbol.Addr < TableSection->VA ||
                      Symbol.Addr >= SectionEnd)
                    continue;
                  if (!ImageGOTOFFTargets.count(Symbol.Addr)) {
                    SiblingBases.clear();
                    break;
                  }
                }
              }
            }
            if (SiblingBases.size() >
                ::neverd::limits::ir::
                    kJumpTableResolverSliceMaxI386GOTOFFSiblingTables)
              SiblingBases.clear();
            for (va_t SiblingBase : SiblingBases) {
              uint32_t SiblingRun = 0;
              va_t SiblingSlot = SiblingBase;
              bool SiblingComplete = true;
              while (SiblingRun < limits::kMaxJumpTableEntries) {
                if (!consumeI386GOTOFFProposalEvidence() ||
                    !consumeI386GOTOFFProposalEvidence(OrderedLookupWork(
                        CurrentImg->CodePtrRelocSlots.size()))) {
                  SiblingComplete = false;
                  break;
                }
                if (!CurrentImg->CodePtrRelocSlots.count(SiblingSlot))
                  break;
                ++SiblingRun;
                if (PointerSize > InvalidVA - SiblingSlot)
                  break;
                SiblingSlot += PointerSize;
              }
              if (!SiblingComplete)
                return false;
              if (!consumeI386GOTOFFProposalEvidence(
                      CurrentImg->Symbols.size()))
                return false;
              const uint64_t SiblingObjectSize =
                  CurrentImg->dataObjectSizeAt(SiblingBase);
              if (SiblingObjectSize != 0 && PointerSize != 0 &&
                  SiblingObjectSize % PointerSize == 0) {
                const uint64_t SizedSlots = SiblingObjectSize / PointerSize;
                if (SizedSlots >= limits::kMinJumpTableEntries &&
                    SizedSlots < SiblingRun &&
                    SizedSlots <= limits::kMaxJumpTableEntries)
                  SiblingRun = static_cast<uint32_t>(SizedSlots);
              }
              if (SiblingRun < limits::kMinJumpTableEntries)
                continue;
              if (!ConsumeProduct(RelAnchorCount, AnchorLookup + 3) ||
                  !ConsumeProduct(AddressOccurrenceCount, AnchorLookup + 3) ||
                  !ConsumeProduct(DataFieldCount,
                                  OwnerQueryWork + AnchorLookup + 4) ||
                  !consumeI386GOTOFFProposalEvidence(AnchorLookup) ||
                  !ConsumeProduct(
                      AnchorUpper,
                      OrderedLookupWork(CurrentImg->CodePtrRelocSlots.size()) +
                          1) ||
                  !consumeI386GOTOFFProposalEvidence(OwnerEndWork) ||
                  !consumeI386GOTOFFProposalEvidence(OrderedLookupWork(
                      CurrentImg->RelCodeTableAnchors.size())) ||
                  !consumeI386GOTOFFProposalEvidence(
                      OrderedLookupWork(DecodedAnchors.size())) ||
                  !ConsumeProduct(DataFieldCount, OwnerQueryWork + 1) ||
                  !consumeI386GOTOFFProposalEvidence(
                      OrderedLookupWork(CurrentImg->CodePtrRelocSlots.size())))
                return false;
              SiblingRun = boundCodePtrRunByNextAnchor(*CurrentImg, SiblingBase,
                                                       PointerSize, SiblingRun,
                                                       DecodedAnchors);
              if (!ExactGOTOFFCodePtrRun(SiblingBase, SiblingRun,
                                         SiblingObjectSize)) {
                if (I386GOTOFFProposalEvidenceIncomplete)
                  return false;
                continue;
              }
              if (!ConsumeProduct(SiblingRuns.size(), 2))
                return false;
              SiblingRuns.push_back({SiblingBase, SiblingRun});
            }
          }

          size_t TotalProposalSlots = Run;
          for (const SiblingGOTOFFRun &Sibling : SiblingRuns) {
            if (Sibling.Slots >
                std::numeric_limits<size_t>::max() - TotalProposalSlots)
              return consumeI386GOTOFFProposalEvidence(
                         std::numeric_limits<size_t>::max()),
                     false;
            TotalProposalSlots += Sibling.Slots;
          }
          // Candidate owns one storage-range node per authenticated GOTOFF
          // run and TotalProposalSlots suppressible slot values.  Pay their
          // construction and destruction before either temporary container
          // is populated.
          if (!ConsumeProduct(SiblingRuns.size() + 1, size_t{2}) ||
              !ConsumeProduct(TotalProposalSlots, size_t{4}))
            return false;
          JumpTableInfo Candidate;
          Candidate.setBaseAddr(TableBase);
          Candidate.EntrySize = PointerSize;
          Candidate.EntryStride = PointerSize;
          Candidate.PhysicalCapacity = Run;
          Candidate.RelocAbsolute = true;
          Candidate.StorageRanges.push_back({TableBase,
                                             static_cast<uint16_t>(PointerSize),
                                             PointerSize, Run});
          Candidate.SuppressibleRelocationSlots.reserve(TotalProposalSlots);
          for (uint32_t Slot = 0; Slot < Run; ++Slot)
            Candidate.SuppressibleRelocationSlots.push_back(
                TableBase + uint64_t(Slot) * PointerSize);
          for (const SiblingGOTOFFRun &Sibling : SiblingRuns) {
            Candidate.StorageRanges.push_back(
                {Sibling.Base, static_cast<uint16_t>(PointerSize), PointerSize,
                 Sibling.Slots});
            for (uint32_t Slot = 0; Slot < Sibling.Slots; ++Slot)
              Candidate.SuppressibleRelocationSlots.push_back(
                  Sibling.Base + uint64_t(Slot) * PointerSize);
          }

          // Mirror budgetedJumpTableProofRoots exactly.  A rank-0 candidate
          // proves itself against the full persistent-root set; later
          // candidates may suppress only exact relocation slots from strictly
          // lower ranks.
          if (!consumeI386GOTOFFProposalEvidence(
                  PriorStrongJumpTableProposals.size()))
            return false;
          size_t StorageCount = Candidate.StorageRanges.size();
          size_t SuppressibleSlotCount =
              Candidate.SuppressibleRelocationSlots.size();
          for (const auto &[Addr, Proposal] : PriorStrongJumpTableProposals) {
            if (Addr == ActiveJumpTableCandidateAddr ||
                (!ActiveJumpTableConsumerAudit &&
                 Proposal.ProofRank >= ActiveJumpTableCandidateDependencyRank))
              continue;
            if (Proposal.StorageRanges.size() >
                    std::numeric_limits<size_t>::max() - StorageCount ||
                Proposal.SuppressibleRelocationSlots.size() >
                    std::numeric_limits<size_t>::max() - SuppressibleSlotCount)
              return consumeI386GOTOFFProposalEvidence(
                         std::numeric_limits<size_t>::max()),
                     false;
            StorageCount += Proposal.StorageRanges.size();
            SuppressibleSlotCount +=
                Proposal.SuppressibleRelocationSlots.size();
          }
          if (!ConsumeProduct(PersistentCFGRoots.size(), size_t{2}) ||
              !ConsumeProduct(RelocatedInstructionAddressOccurrences.size(),
                              size_t{2}) ||
              !ConsumeProduct(StorageCount, size_t{2}) ||
              !ConsumeProduct(SuppressibleSlotCount, size_t{4}) ||
              !consumeI386GOTOFFProposalEvidence(
                  ProtectedJumpTableRelocationSlots
                      ? ProtectedJumpTableRelocationSlots->size()
                      : 0) ||
              !ConsumeProduct(SuppressibleSlotCount, StorageCount) ||
              !ConsumeProduct(RelocationCFGRootSources.size(), size_t{2}))
            return false;
          if (StorageCount > std::numeric_limits<size_t>::max() - 2)
            return consumeI386GOTOFFProposalEvidence(
                       std::numeric_limits<size_t>::max()),
                   false;
          for (const auto &[Target, Sources] : RelocationCFGRootSources) {
            (void)Target;
            if (!ConsumeProduct(Sources.size(), StorageCount + 2))
              return false;
          }
          // Candidate.StorageRanges carries the exact boundary authenticated
          // above, so jumpTableProofRoots consumes it directly without
          // rebuilding the anchor/boundary inventory a second time.
          ProposalRoots = jumpTableProofRoots(Candidate, &DecodedAnchors);
        }
      }
      if (!ConsumeProduct(
              ProposalRootKeyWork,
              OrderedLookupWork(I386GOTOFFProposalRootCache.size() + 1)) ||
          !ConsumeProduct(ProposalRootKeyWork, 2) ||
          !consumeI386GOTOFFProposalEvidence(1))
        return false;
      Cached = I386GOTOFFProposalRootCache
                   .emplace(ProposalRootKey, std::move(ProposalRoots))
                   .first;
    }
    if (Cached->second) {
      // Source traversal plus destination nodes and their stage cleanup.
      if (!ConsumeProduct(Cached->second->size(), 3))
        return false;
      ActiveJumpTableProofRoots = *Cached->second;
    }
  }

  std::vector<va_t> ProofRootIdentity;
  if (ActiveJumpTableProofRoots) {
    // Set traversal, vector elements, and eventual key/vector destruction.
    if (!ConsumeProduct(ActiveJumpTableProofRoots->size(), 3)) {
      RestoreProofRoots();
      return false;
    }
    ProofRootIdentity.assign(ActiveJumpTableProofRoots->begin(),
                             ActiveJumpTableProofRoots->end());
  }
  const NdVar &BaseInput = Use.Inputs[BaseSide];
  // A later dispatch may be unreachable until an earlier dispatch closes its
  // finite edge set. Borrow only immutable, strictly lower-rank CFG facts.
  // Published edges take precedence: an older provisional subset must never
  // replace the ordinary graph. Neither query may borrow storage authority.
  std::map<va_t, std::vector<va_t>> ModelReachEdgeOverrides;
  if (CandidateFiniteProofDecodeOnly) {
    // A fresh candidate-only graph may use all authenticated physical slots
    // as an inductive successor hypothesis.  This map is absent from the
    // owner builder and never enters its provisional or strong proposal maps.
    const size_t ModeledBranches = CandidateFiniteProofModelEdges.size();
    if (CandidateProposalStageActive ||
        (ModeledBranches < 2 || ModeledBranches > 8 ||
         ModeledBranches % 2 != 0) ||
        !ConsumeProduct(ModeledBranches, 8)) {
      RestoreProofRoots();
      return false;
    }
    for (const auto &[Addr, Targets] : CandidateFiniteProofModelEdges) {
      if (!consumeI386GOTOFFProposalEvidence(OrderedLookupWork(Insns.size())) ||
          !ConsumeProduct(Targets.size(), 3) ||
          !consumeI386GOTOFFProposalEvidence(
              OrderedLookupWork(ModelReachEdgeOverrides.size()) + 3)) {
        RestoreProofRoots();
        return false;
      }
      const auto Found = Insns.find(Addr);
      if (Found == Insns.end() || !Found->second.IsBranch ||
          !Found->second.IsIndirect ||
          !Found->second.JumpTableTargets.empty() || Targets.empty()) {
        RestoreProofRoots();
        return false;
      }
      ModelReachEdgeOverrides.emplace(Addr, Targets);
    }
  }
  if (CandidateProposalStageActive) {
    if (!ConsumeProduct(PriorProvisionalRelativeEdges.size(), 8)) {
      RestoreProofRoots();
      return false;
    }
    for (const auto &[Addr, Proposal] : PriorProvisionalRelativeEdges) {
      if (Proposal.CompleteRuntimeStorageRange ||
          Proposal.StablePublishedTargetReplay ||
          !detail::canBorrowProvisionalRelativeEdge(
              ActiveJumpTableCandidateAddr,
              ActiveJumpTableCandidateDependencyRank, Addr, Proposal.ProofRank))
        continue;
      if (!consumeI386GOTOFFProposalEvidence(OrderedLookupWork(Insns.size()))) {
        RestoreProofRoots();
        return false;
      }
      const auto Donor = Insns.find(Addr);
      if (Donor == Insns.end() || !Donor->second.JumpTableTargets.empty() ||
          Proposal.Targets.empty())
        continue;
      if (!ConsumeProduct(Proposal.Targets.size(), 3) ||
          !consumeI386GOTOFFProposalEvidence(
              OrderedLookupWork(ModelReachEdgeOverrides.size()) + 3)) {
        RestoreProofRoots();
        return false;
      }
      ModelReachEdgeOverrides.emplace(Addr, Proposal.Targets);
    }
  }
  I386GOTOFFModelReachCacheKey CacheKey = std::make_tuple(
      ActiveJumpTableCandidateAddr, Use.Addr, Use.Seq, BaseSide, TableBase,
      static_cast<uint8_t>(BaseInput.Space), BaseInput.Offset, BaseInput.Size,
      static_cast<uint8_t>(BaseInput.Provenance), BaseInput.AddressOwnerVA,
      std::move(ProofRootIdentity));
  I386GOTOFFAmbiguityReplayKey ReplayKey = std::make_tuple(
      ActiveJumpTableCandidateAddr, Use.Addr, Use.Seq, BaseSide, TableBase);
  const size_t CacheKeyWork = std::get<10>(CacheKey).size() + 11;
  constexpr size_t ReplayKeyWork = 5;
  auto PrepayKeySetInsert = [&](const auto &Set) {
    return ConsumeProduct(ReplayKeyWork, OrderedLookupWork(Set.size())) &&
           ConsumeProduct(ReplayKeyWork, 1) &&
           consumeI386GOTOFFProposalEvidence(1);
  };
  auto PublishCompletedAmbiguousQuery =
      [&](const I386GOTOFFModelReachResult &Result) {
        if (!Result.AmbiguousQueryIssued)
          return true;
        if (!PrepayKeySetInsert(StageReplayedI386GOTPCKeys))
          return false;
        if (Result.AmbiguousReach &&
            !PrepayKeySetInsert(CurrentI386GOTOFFAmbiguityKeys))
          return false;
        StageReplayedI386GOTPCKeys.insert(ReplayKey);
        if (Result.AmbiguousReach)
          CurrentI386GOTOFFAmbiguityKeys.insert(ReplayKey);
        return true;
      };
  if (!ConsumeProduct(CacheKeyWork,
                      OrderedLookupWork(I386GOTOFFModelReachCache.size()))) {
    RestoreProofRoots();
    return false;
  }
  // The cache key describes the ordinary graph, not a provisional overlay.
  const auto Cached = ModelReachEdgeOverrides.empty()
                          ? I386GOTOFFModelReachCache.find(CacheKey)
                          : I386GOTOFFModelReachCache.end();
  if (Cached != I386GOTOFFModelReachCache.end()) {
    if (!PublishCompletedAmbiguousQuery(Cached->second)) {
      RestoreProofRoots();
      return false;
    }
    if (Cached->second.AmbiguousReach)
      I386GOTOFFAmbiguousModelReach = true;
    I386GOTOFFPrivateFrameModelAuthenticated |=
        Cached->second.Authenticated && !Cached->second.AmbiguousReach;
    RestoreProofRoots();
    return Cached->second.Authenticated && !Cached->second.AmbiguousReach;
  }

  std::vector<JumpTableValueQuery> Queries;
  if (!consumeI386GOTOFFProposalEvidence(6)) {
    RestoreProofRoots();
    return false;
  }
  Queries.reserve(2);
  std::optional<size_t> AuthenticatedQuery;
  std::optional<size_t> AmbiguousQuery;
  if (!Alternatives.empty()) {
    AuthenticatedQuery = Queries.size();
    JumpTableValueQuery Query;
    Query.Candidate = Use.Inputs[BaseSide];
    Query.UseAddr = Use.Addr;
    Query.UseSeq = Use.Seq;
    Query.Alternatives = std::move(Alternatives);
    Query.AllowPrivateFrameMemoryAcrossCalls = true;
    Queries.push_back(std::move(Query));
  }
  if (!AmbiguousAlternatives.empty()) {
    AmbiguousQuery = Queries.size();
    JumpTableValueQuery Query;
    Query.Candidate = Use.Inputs[BaseSide];
    Query.UseAddr = Use.Addr;
    Query.UseSeq = Use.Seq;
    Query.Alternatives = std::move(AmbiguousAlternatives);
    Query.AllowPrivateFrameMemoryAcrossCalls = true;
    Query.Relation = JumpTableValueRelation::MayDepend;
    Queries.push_back(std::move(Query));
  }
  bool AnalysisComplete = false;
  std::vector<bool> QueryAnalysisComplete;
  I386GOTOFFGraphQueryIssuedForTesting = true;
  // A previously published sibling GOTOFF table can make this exact model
  // query cross the expanded dispatch graph before its memoized cycle closes.
  // Keep the stricter generic limit elsewhere; this proposal proof continues
  // to debit the same dedicated and candidate-wide evidence accounts.
  const std::vector<bool> Matches = tableValuesMatchAtUses(
      Queries, &AnalysisComplete, &QueryAnalysisComplete,
      /*CandidateBranchOverride=*/InvalidVA,
      /*CandidateTargetsOverride=*/nullptr,
      &I386GOTOFFProposalEvidenceRemaining,
      /*LocalMatchEvidenceLimit=*/0,
      /*CandidateBranchesSharingTargets=*/nullptr,
      /*QueryUnsignedFeasibleMasks=*/nullptr,
      limits::kMaxJumpTableExpandedResolverDepth,
      ModelReachEdgeOverrides.empty() ? nullptr : &ModelReachEdgeOverrides);
  auto QueryComplete = [&](size_t Index) {
    return Index < Matches.size() && Index < QueryAnalysisComplete.size() &&
           QueryAnalysisComplete[Index];
  };
  const bool IssuedQueriesComplete =
      AnalysisComplete && Matches.size() == Queries.size() &&
      QueryAnalysisComplete.size() == Queries.size() &&
      std::all_of(QueryAnalysisComplete.begin(), QueryAnalysisComplete.end(),
                  [](bool Complete) { return Complete; });
  if (!IssuedQueriesComplete) {
    I386GOTOFFGraphQueryBudgetExhaustedForTesting |=
        I386GOTOFFProposalEvidenceRemaining == 0;
    // A graph/resource-incomplete query has no cacheable semantic result.
    // Mark the candidate stage incomplete transactionally; a later graph with
    // a fresh allowance must replay both authenticated and ambiguous paths.
    I386GOTOFFProposalEvidenceIncomplete = true;
    RestoreProofRoots();
    return false;
  }
  I386GOTOFFModelReachResult Result;
  Result.Authenticated = AuthenticatedQuery &&
                         QueryComplete(*AuthenticatedQuery) &&
                         Matches[*AuthenticatedQuery];
  Result.AmbiguousQueryIssued = AmbiguousQuery.has_value();
  Result.AmbiguousReach = AmbiguousQuery && QueryComplete(*AmbiguousQuery) &&
                          Matches[*AmbiguousQuery];
  // Prepay both the generation-local replay records and the cache's ordered
  // insertion/key ownership before publishing any of them.  CacheKey's root
  // vector is copied into each set but moved into the cache node.
  if (Result.AmbiguousQueryIssued) {
    if (!PrepayKeySetInsert(StageReplayedI386GOTPCKeys) ||
        (Result.AmbiguousReach &&
         !PrepayKeySetInsert(CurrentI386GOTOFFAmbiguityKeys))) {
      RestoreProofRoots();
      return false;
    }
  }
  if (!ConsumeProduct(
          CacheKeyWork,
          OrderedLookupWork(I386GOTOFFModelReachCache.size() + 1)) ||
      !ConsumeProduct(CacheKeyWork, 2) ||
      !consumeI386GOTOFFProposalEvidence(1)) {
    RestoreProofRoots();
    return false;
  }
  if (Result.AmbiguousQueryIssued)
    StageReplayedI386GOTPCKeys.insert(ReplayKey);
  if (Result.AmbiguousReach)
    CurrentI386GOTOFFAmbiguityKeys.insert(ReplayKey);
  if (Result.AmbiguousReach)
    I386GOTOFFAmbiguousModelReach = true;
  I386GOTOFFPrivateFrameModelAuthenticated |=
      Result.Authenticated && !Result.AmbiguousReach;
  if (ModelReachEdgeOverrides.empty())
    I386GOTOFFModelReachCache.emplace(std::move(CacheKey), Result);
  RestoreProofRoots();
  return Result.Authenticated && !Result.AmbiguousReach;
}

/// Resolve a LOAD address of the form INT_ADD(base, index*scale) into its
/// base register, requiring a genuine scaled index so plain pointer loads
/// are not mistaken for tables.
bool CFGBuilder::analyzeTableLoadAddr(
    const std::vector<LowOp> &Ops, int FromIdx, const NdVar &AddrV,
    uint64_t &BaseReg, uint64_t &IndexReg, bool &HasScaledIndex, uint64_t &Disp,
    NdVar *IndexValue, va_t *IndexUseAddr, int *IndexUseSeq,
    JumpTableValueOccurrence *AddressOccurrence,
    JumpTableFrameAddressUse *FrameRuntimeBase) const {
  Disp = 0;
  // The effective address may be materialised in a register and copied to the
  // load operand (`lea base(,idx,8),%rN; mov %rN,%rM; jmp *(%rM)` — the
  // threaded/interleaved dispatch shape); follow the COPY chain (through both
  // temps and registers) to the defining INT_ADD.
  const int AddIdx = jumpTableAddressDef(
      Ops, FromIdx, AddrV, CurrentImg ? CurrentImg->getPointerSize() : 0);
  if (AddIdx < 0 || Ops[AddIdx].Opcode != NdOp::INT_ADD ||
      Ops[AddIdx].NumInputs < 2)
    return false;

  const IndexLane Lane = CurrentImg && isMIPSN64(CurrentImg->Arch)
                             ? IndexLane::MIPS64
                             : IndexLane::Full;
  for (int Which = 0; Which < 2; ++Which) {
    NdVar CandidateValue;
    va_t CandidateUseAddr = InvalidVA;
    int CandidateUseSeq = -1;
    uint64_t Idx = scaledIndexSource(Ops, AddIdx - 1, Ops[AddIdx].Inputs[Which],
                                     &CandidateValue, &CandidateUseAddr,
                                     &CandidateUseSeq, Lane);
    if (Idx == InvalidVA)
      continue;
    uint64_t Reg =
        traceToRegister(Ops, AddIdx - 1, Ops[AddIdx].Inputs[1 - Which]);
    if (Reg != InvalidVA) {
      BaseReg = Reg;
      IndexReg = Idx;
      HasScaledIndex = true;
      if (IndexValue)
        *IndexValue = CandidateValue;
      if (IndexUseAddr)
        *IndexUseAddr = CandidateUseAddr;
      if (IndexUseSeq)
        *IndexUseSeq = CandidateUseSeq;
      if (AddressOccurrence)
        *AddressOccurrence = {Ops[AddIdx].Output, Ops[AddIdx].Addr,
                              Ops[AddIdx].Seq,
                              /*DefinedAtPoint=*/true};
      if (FrameRuntimeBase)
        *FrameRuntimeBase = {{Ops[AddIdx].Inputs[1 - Which], Ops[AddIdx].Addr,
                              Ops[AddIdx].Seq, /*DefinedAtPoint=*/false},
                             /*ByteAddend=*/0};
      return true;
    }
  }

  // Displaced indexed form: addr = (base + index*scale) + disp.  Peel the
  // outer constant and recurse into the inner `base + index*scale`.  The
  // caller separately authenticates i386 ELF GOTOFF semantics; on other
  // targets this is an ordinary signed address displacement (for example a PE
  // image base plus a table RVA).
  for (int Which = 0; Which < 2; ++Which) {
    if (!Ops[AddIdx].Inputs[Which].isConst())
      continue;
    uint64_t D = Ops[AddIdx].Inputs[Which].Offset;
    int InnerIdx =
        jumpTableAddressDef(Ops, AddIdx - 1, Ops[AddIdx].Inputs[1 - Which],
                            CurrentImg ? CurrentImg->getPointerSize() : 0);
    const bool WordAdd =
        CurrentImg && hasMIPS32BitAddressIn64BitGPR(CurrentImg->Arch) &&
        InnerIdx >= 0 && Ops[InnerIdx].Opcode == NdOp::INT_SEXT &&
        Ops[InnerIdx].NumInputs == 1 &&
        Ops[InnerIdx].Output.Size == sizeof(uint64_t) &&
        Ops[InnerIdx].Inputs[0].Size == sizeof(uint32_t);
    if (WordAdd)
      InnerIdx = jumpTableAddressDef(Ops, InnerIdx - 1, Ops[InnerIdx].Inputs[0],
                                     CurrentImg->getPointerSize());
    if (InnerIdx < 0 || Ops[InnerIdx].Opcode != NdOp::INT_ADD ||
        Ops[InnerIdx].NumInputs < 2)
      continue;
    const bool ExactGOTOFF = isExactI386GOTOFFInput(Ops[AddIdx], Which);
    for (int W2 = 0; W2 < 2; ++W2) {
      NdVar CandidateValue;
      va_t CandidateUseAddr = InvalidVA;
      int CandidateUseSeq = -1;
      int ScaledAt = InnerIdx, BaseAt = InnerIdx;
      if (WordAdd) {
        ScaledAt = mipsWordSource(Ops, InnerIdx, Ops[InnerIdx].Inputs[W2]);
        BaseAt = mipsWordSource(Ops, InnerIdx, Ops[InnerIdx].Inputs[1 - W2]);
        if (ScaledAt < 0 || BaseAt < 0)
          continue;
      }
      uint64_t Idx = scaledIndexSource(
          Ops, ScaledAt - 1, Ops[ScaledAt].Inputs[WordAdd ? 0 : W2],
          &CandidateValue, &CandidateUseAddr, &CandidateUseSeq,
          WordAdd ? IndexLane::MIPSWord : Lane);
      if (Idx == InvalidVA)
        continue;
      uint64_t Reg = traceToRegister(Ops, BaseAt - 1,
                                     Ops[BaseAt].Inputs[WordAdd ? 0 : 1 - W2]);
      if (Reg != InvalidVA) {
        std::optional<int64_t> SignedDisp = stackSignedDelta(
            Ops[AddIdx].Inputs[Which], Ops[AddIdx].Output.Size);
        const bool ExactModelReaches =
            ExactGOTOFF && exactI386ModelZeroReaches(Ops[InnerIdx], 1 - W2, D);
        if (!SignedDisp && ExactModelReaches)
          SignedDisp = static_cast<int32_t>(D);
        if (!SignedDisp)
          continue;
        BaseReg = Reg;
        IndexReg = Idx;
        HasScaledIndex = true;
        Disp = D;
        if (IndexValue)
          *IndexValue = CandidateValue;
        if (IndexUseAddr)
          *IndexUseAddr = CandidateUseAddr;
        if (IndexUseSeq)
          *IndexUseSeq = CandidateUseSeq;
        if (AddressOccurrence)
          *AddressOccurrence = {Ops[AddIdx].Output, Ops[AddIdx].Addr,
                                Ops[AddIdx].Seq,
                                /*DefinedAtPoint=*/true};
        if (FrameRuntimeBase)
          *FrameRuntimeBase = {{Ops[InnerIdx].Inputs[1 - W2],
                                Ops[InnerIdx].Addr, Ops[InnerIdx].Seq,
                                /*DefinedAtPoint=*/false},
                               *SignedDisp};
        return true;
      }
    }
  }
  return false;
}

//===----------------------------------------------------------------------===//
// CFG-aware, lane-aware guard/index provenance
//===----------------------------------------------------------------------===//

bool CFGBuilder::tableIndexMatchesValueAtUse(const NdVar &Candidate,
                                             va_t UseAddr, int UseSeq,
                                             const JumpTableInfo &Info,
                                             bool AllowZeroExtension,
                                             bool AllowSignExtension) const {
  std::vector<JumpTableValueOccurrence> Alternatives =
      Info.IndexValueAlternatives;
  if (Alternatives.empty())
    Alternatives.push_back({Info.IndexValueAtUse, Info.IndexUseAddr,
                            Info.IndexUseSeq, Info.IndexValueDefinedAtUse});
  std::vector<bool> Results = tableValuesMatchAtUses(
      {{Candidate, UseAddr, UseSeq, std::move(Alternatives), AllowZeroExtension,
        AllowSignExtension}});
  return !Results.empty() && Results.front();
}

const std::vector<std::pair<va_t, size_t>> &
CFGBuilder::armRel32Relocations() const {
  ARMRel32Index &Index = ARMRel32Relocations;
  const std::vector<RelocationEntry> &Relocations = CurrentImg->Relocations;
  if (Index.Image != CurrentImg || Index.Data != Relocations.data() ||
      Index.Size != Relocations.size()) {
    Index.Image = CurrentImg;
    Index.Data = Relocations.data();
    Index.Size = Relocations.size();
    Index.Fields.clear();
    for (size_t I = 0; I < Relocations.size(); ++I)
      if (Relocations[I].Type == llvm::ELF::R_ARM_REL32)
        Index.Fields.emplace_back(Relocations[I].Address, I);
    llvm::sort(Index.Fields);
  }
  return Index.Fields;
}

std::optional<bool> CFGBuilder::queryPEImageBaseAtUse(
    const BinaryImage &Img, const JumpTableValueOccurrence &Use,
    size_t *CandidateEvidenceBudget, ResolverQueryScope *ReadOnlyScope) const {
  if (Img.IsRelocatable || !Img.isCOFF() || Img.Arch != Arch::X64 ||
      Img.getPointerSize() != 8)
    return false;
  if (!CandidateEvidenceBudget || CurrentImg != &Img)
    return std::nullopt;
  // Prepay the query/alternative objects, their buffer and fixed field work.
  // The shared query debits graph construction, value reconstruction and result
  // storage from this same candidate/stage account.
  if (!consumeResolverGraphWork(CandidateEvidenceBudget, 48))
    return std::nullopt;
  if (Use.DefinedAtPoint || Use.Addr == InvalidVA || Use.Seq < 0 ||
      Use.Value.Size != 8 || (!Use.Value.isReg() && !Use.Value.isTemp()))
    return false;
  JumpTableValueQuery Query;
  Query.Candidate = Use.Value;
  Query.UseAddr = Use.Addr;
  Query.UseSeq = Use.Seq;
  Query.Alternatives = {{NdVar::address(Img.Base, 8), InvalidVA, -1, false}};
  bool Complete = false;
  const std::vector<bool> Matches = tableValuesMatchAtUses(
      {Query}, &Complete, nullptr, InvalidVA, nullptr, CandidateEvidenceBudget,
      limits::kMaxJumpTableRoleMatchEvidenceWork, nullptr, nullptr,
      limits::kMaxJumpTableExpandedResolverDepth, nullptr, true, ReadOnlyScope);
  if (!Complete || Matches.size() != 1)
    return std::nullopt;
  return Matches.front();
}

std::optional<va_t> CFGBuilder::queryConstantAddressAtUse(
    const BinaryImage &Img, const JumpTableValueOccurrence &Use,
    size_t *CandidateEvidenceBudget, bool &AnalysisComplete,
    ResolverQueryScope *ReadOnlyScope) const {
  AnalysisComplete = false;
  if (!CandidateEvidenceBudget || CurrentImg != &Img ||
      !consumeResolverGraphWork(CandidateEvidenceBudget, 48))
    return std::nullopt;
  if (Use.DefinedAtPoint || Use.Addr == InvalidVA || Use.Seq < 0 ||
      Use.Value.Size != Img.getPointerSize() ||
      (!Use.Value.isReg() && !Use.Value.isTemp() && !Use.Value.isConst())) {
    AnalysisComplete = true;
    return std::nullopt;
  }
  JumpTableValueQuery Query;
  Query.Candidate = Use.Value;
  Query.UseAddr = Use.Addr;
  Query.UseSeq = Use.Seq;
  Query.Relation = JumpTableValueRelation::ConstantAddress;
  std::vector<std::optional<va_t>> Addresses;
  const auto Results = tableValuesMatchAtUses(
      {Query}, &AnalysisComplete, nullptr, InvalidVA, nullptr,
      CandidateEvidenceBudget, limits::kMaxJumpTableRoleMatchEvidenceWork,
      nullptr, nullptr, limits::kMaxJumpTableExpandedResolverDepth, nullptr,
      true, ReadOnlyScope, &Addresses);
  if (Results.size() != 1 || Addresses.size() != 1)
    AnalysisComplete = false;
  if (!AnalysisComplete || !Results.front())
    return std::nullopt;
  return Addresses.front();
}

std::optional<va_t> CFGBuilder::foldTableAddressAtUse(
    const BinaryImage &Img, const InsnRecord &Rec,
    const JumpTableValueOccurrence &Use, uint64_t LegacyReg, va_t LegacyCutoff,
    size_t *CandidateEvidenceBudget, bool &AnalysisComplete,
    bool AllowUnmappedCOFFImageBase, ResolverQueryScope *ReadOnlyScope) const {
  auto Address = queryConstantAddressAtUse(Img, Use, CandidateEvidenceBudget,
                                           AnalysisComplete, ReadOnlyScope);
  if (Address || !AnalysisComplete)
    return Address;
  if (LegacyReg == InvalidVA)
    return std::nullopt;
  return foldRegConstant(
      Img, Rec, LegacyReg, LegacyCutoff,
      [&](size_t Amount) {
        if (!consumeResolverGraphWork(CandidateEvidenceBudget, Amount)) {
          AnalysisComplete = false;
          return false;
        }
        return true;
      },
      /*RequireMappedValue=*/true, AllowUnmappedCOFFImageBase);
}

std::vector<bool> CFGBuilder::tableValuesMatchAtUses(
    const std::vector<JumpTableValueQuery> &Queries, bool *AnalysisComplete,
    std::vector<bool> *QueryAnalysisComplete, va_t CandidateBranchOverride,
    const std::vector<va_t> *CandidateTargetsOverride, size_t *GraphWorkBudget,
    size_t LocalMatchEvidenceLimit,
    const std::set<va_t> *CandidateBranchesSharingTargets,
    std::vector<JumpTableFeasibleSet> *QueryUnsignedFeasibleMasks,
    uint32_t ResolverDepthLimit,
    const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides,
    bool UseGroupContext, ResolverQueryScope *ReadOnlyScope,
    std::vector<std::optional<va_t>> *QueryConstants) const {
  if (UseGroupContext && GuardedGroupProofContext)
    CertifiedEdgeOverrides =
        CandidateTargetsOverride && CandidateTargetsOverride->empty()
            ? &GuardedGroupProofContext->EmptyEdges
            : &GuardedGroupProofContext->Edges;
  if (AnalysisComplete)
    *AnalysisComplete = false;
  if (QueryAnalysisComplete)
    QueryAnalysisComplete->clear();
  if (QueryUnsignedFeasibleMasks)
    QueryUnsignedFeasibleMasks->clear();
  if (QueryConstants)
    QueryConstants->clear();
  RequestedCompleteJumpTableProof = true;
  size_t ResultStorage = Queries.size();
  if (QueryAnalysisComplete) {
    if (Queries.size() > std::numeric_limits<size_t>::max() - ResultStorage) {
      if (GraphWorkBudget)
        *GraphWorkBudget = 0;
      return {};
    }
    ResultStorage += Queries.size();
  }
  if (QueryUnsignedFeasibleMasks) {
    if (Queries.size() > std::numeric_limits<size_t>::max() - ResultStorage) {
      if (GraphWorkBudget)
        *GraphWorkBudget = 0;
      return {};
    }
    ResultStorage += Queries.size();
  }
  if (QueryConstants) {
    if (Queries.size() > std::numeric_limits<size_t>::max() - ResultStorage) {
      if (GraphWorkBudget)
        *GraphWorkBudget = 0;
      return {};
    }
    ResultStorage += Queries.size();
  }
  // A budgeted query may return an empty batch on exhaustion; every fixed-point
  // caller treats a size mismatch as incomplete.  This lets us charge output
  // storage before allocating it instead of allocating an attacker-sized false
  // vector after the shared allowance has already run out.  Null-budget legacy
  // callers retain the established one-result-per-query shape.
  const size_t ResultFixedWork =
      (QueryAnalysisComplete ? size_t{4} : size_t{2}) +
      (QueryUnsignedFeasibleMasks ? size_t{2} : size_t{0}) +
      (QueryConstants ? size_t{2} : size_t{0});
  if ((ResultStorage != 0 &&
       3 > std::numeric_limits<size_t>::max() / ResultStorage) ||
      ResultStorage * 3 >
          std::numeric_limits<size_t>::max() - ResultFixedWork) {
    if (GraphWorkBudget)
      *GraphWorkBudget = 0;
    return {};
  }
  if (!consumeResolverGraphWork(GraphWorkBudget,
                                ResultStorage * 3 + ResultFixedWork))
    return {};
  std::vector<bool> Results(Queries.size(), false);
  if (QueryAnalysisComplete)
    QueryAnalysisComplete->assign(Queries.size(), false);
  if (QueryUnsignedFeasibleMasks)
    QueryUnsignedFeasibleMasks->assign(Queries.size(), JumpTableFeasibleSet{});
  if (QueryConstants)
    QueryConstants->assign(Queries.size(), std::nullopt);
  if (!JumpTableProofContextComplete || !CurrentImg || Queries.empty())
    return Results;
  const bool NumbersAreAddresses = CurrentImg->numbersAreAddresses();
  if (CandidateTargetsOverride && CandidateBranchesSharingTargets &&
      GraphWorkBudget) {
    const size_t Lookup =
        orderedSetLookupWork(CandidateBranchesSharingTargets->size());
    if (!Insns.empty() &&
        Lookup > std::numeric_limits<size_t>::max() / Insns.size()) {
      *GraphWorkBudget = 0;
      return Results;
    }
    if (!consumeResolverGraphWork(GraphWorkBudget, Insns.size() * Lookup))
      return Results;
  }
  if (CertifiedEdgeOverrides && GraphWorkBudget) {
    const size_t Lookup = orderedSetLookupWork(CertifiedEdgeOverrides->size());
    if (!Insns.empty() &&
        Lookup > std::numeric_limits<size_t>::max() / Insns.size()) {
      *GraphWorkBudget = 0;
      return Results;
    }
    if (!consumeResolverGraphWork(GraphWorkBudget, Insns.size() * Lookup))
      return Results;
  }
  bool Complete = true;
  bool HasRepeatableRefusal = false;
  bool NonRepeatableAnalysisIncomplete = false;
  const uint32_t MaxResolverDepth =
      ResolverDepthLimit != 0 ? ResolverDepthLimit
                              : limits::kMaxJumpTableGuardExpressionDepth;
  if (QueryAnalysisComplete)
    std::fill(QueryAnalysisComplete->begin(), QueryAnalysisComplete->end(),
              true);
  auto markIncomplete = [&](size_t QueryIndex, bool RepeatableRefusal = false) {
    Complete = false;
    HasRepeatableRefusal |= RepeatableRefusal;
    NonRepeatableAnalysisIncomplete |= !RepeatableRefusal;
    if (QueryAnalysisComplete)
      (*QueryAnalysisComplete)[QueryIndex] = false;
  };

  // A scope belongs to one const owner; scratch builders and nested resolver
  // invocations cannot borrow its validation. Null-budget legacy queries keep
  // their uncached path, including its established result/completion shape.
  if (ReadOnlyScope && &ReadOnlyScope->Owner != this)
    ReadOnlyScope = nullptr;
  const std::set<va_t> &ProofRoots = ActiveJumpTableProofRoots
                                         ? *ActiveJumpTableProofRoots
                                         : PersistentCFGRoots;
  std::vector<ResolverInsnSnapshot> Snapshot;
  bool GraphComplete = false;
  const auto GraphLease = [&]() -> ResolverGraphCache::Lease {
    if (GraphWorkBudget && ReadOnlyScope && ReadOnlyScope->State &&
        ReadOnlyScope->State->matches(
            ProofRoots, CandidateBranchOverride, CandidateTargetsOverride,
            CandidateBranchesSharingTargets, CertifiedEdgeOverrides)) {
      const auto &Saved = *ReadOnlyScope->State;
      // Pay both full cold charges. A smaller allowance must still exhaust at
      // the graph boundary and clear every per-query completion flag.
      GraphComplete =
          consumeResolverGraphWork(GraphWorkBudget, Saved.SnapshotWork) &&
          consumeResolverGraphWork(GraphWorkBudget, Saved.Graph->Work);
      ResolverGraphCache::Lease Lease;
      if (GraphComplete) {
        Lease.Cached = Saved.Graph;
        ResolverGraphCache::promote(CachedResolverGraph, Saved.Graph);
      }
      return Lease;
    }
    const size_t BeforeSnapshot = GraphWorkBudget ? *GraphWorkBudget : 0;
    if (!copyResolverInsnSnapshots(
            Insns, Snapshot,
            [&](va_t Addr, const auto &Rec) -> const std::vector<va_t> & {
              if (CandidateTargetsOverride &&
                  (Addr == CandidateBranchOverride ||
                   (CandidateBranchesSharingTargets &&
                    CandidateBranchesSharingTargets->count(Addr))))
                return *CandidateTargetsOverride;
              if (CertifiedEdgeOverrides) {
                const auto Override = CertifiedEdgeOverrides->find(Addr);
                if (Override != CertifiedEdgeOverrides->end())
                  return Override->second;
              }
              return Rec.JumpTableTargets;
            },
            [&](size_t Amount) {
              return consumeResolverGraphWork(GraphWorkBudget, Amount);
            }))
      return {};
    const size_t SnapshotWork =
        GraphWorkBudget ? BeforeSnapshot - *GraphWorkBudget : 0;
    auto Lease = ResolverGraphCache::acquire(*this, Snapshot, ProofRoots,
                                             GraphWorkBudget, GraphComplete);
    if (ReadOnlyScope) {
      ReadOnlyScope->State.reset();
      // A scope replays its graph's charge: an unmetered graph has none.
      if (GraphComplete && Lease.Cached && GraphWorkBudget &&
          ResolverQueryState::canRetain(CandidateTargetsOverride,
                                        CandidateBranchesSharingTargets,
                                        CertifiedEdgeOverrides))
        ReadOnlyScope->State = std::make_shared<ResolverQueryState>(
            Lease.Cached, SnapshotWork, CandidateBranchOverride,
            CandidateTargetsOverride, CandidateBranchesSharingTargets,
            CertifiedEdgeOverrides);
    }
    return Lease;
  }();
  if (!GraphComplete) {
    if (QueryAnalysisComplete)
      std::fill(QueryAnalysisComplete->begin(), QueryAnalysisComplete->end(),
                false);
    return Results;
  }
  const ResolverFlowGraph &Graph = GraphLease.graph();
  const auto &ReusedGraph = GraphLease.Cached;
  // A cache hit pays the full cold graph charge, including storage ownership.
  // Resource-incomplete graphs never enter the cache. Reuse a value batch only
  // after every ordinary graph/output charge, and only when the remaining
  // allowance can pay its full cold value-analysis charge. A stored refusal
  // also binds the independent match/depth limits and restores every query's
  // completion flag. A smaller outer allowance takes the normal exhaustion
  // path.
  const size_t DefaultMatchEvidenceLimit =
      ActiveJumpTableConsumerAudit
          ? limits::kMaxJumpTableConsumerAuditMatchEvidenceWork
          : limits::kMaxJumpTableValueMatchEvidenceWork;
  const size_t InitialMatchBudget =
      GraphWorkBudget
          ? (LocalMatchEvidenceLimit != 0 ? LocalMatchEvidenceLimit
                                          : DefaultMatchEvidenceLimit)
          : limits::kMaxJumpTableEntries;
  const size_t ValueWorkBefore = GraphWorkBudget ? *GraphWorkBudget : 0;
  // A metered query's graph holds metered batches only, and an unmetered
  // query's graph unmetered ones, which charge nothing.
  if (ReusedGraph)
    if (const auto *Batch = ReusedGraph->findValueBatch(
            *this, Queries, MaxResolverDepth, InitialMatchBudget,
            QueryAnalysisComplete != nullptr,
            QueryUnsignedFeasibleMasks != nullptr, QueryConstants != nullptr,
            GraphWorkBudget ? *GraphWorkBudget
                            : std::numeric_limits<size_t>::max())) {
      if (GraphWorkBudget)
        *GraphWorkBudget -= Batch->Work;
      Results = Batch->Results;
      if (QueryAnalysisComplete)
        *QueryAnalysisComplete = Batch->Completions;
      if (QueryUnsignedFeasibleMasks)
        *QueryUnsignedFeasibleMasks = Batch->Masks;
      if (QueryConstants)
        *QueryConstants = Batch->Constants;
      if (AnalysisComplete)
        *AnalysisComplete = Batch->Complete;
      return Results;
    }
  // Pointer-named opaque values and merges have allocation-dependent lengths,
  // hence allocation-dependent evidence charges. Do not cache those batches.
  bool UsedPointerSymbol = false;
  bool UsedCurrentImageEvidence = false;
  // Graph construction is only the first half of one evidence query.  Keep
  // charging the same candidate-local account while reconstructing frame,
  // memory and value state, and while matching/symbolizing the resulting DAG.
  // A null pointer preserves the established unmetered callers outside the
  // candidate-local fixed point; a supplied account never receives a fresh
  // post-graph allowance.
  bool EvidenceBudgetExhausted = false;
  auto consumeEvidence = [&](size_t Amount = 1) {
    if (!consumeResolverGraphWork(GraphWorkBudget, Amount)) {
      EvidenceBudgetExhausted = true;
      Complete = false;
      return false;
    }
    return true;
  };
  auto consumeEvidenceSum = [&](std::initializer_list<size_t> Terms) -> bool {
    const size_t Max = std::numeric_limits<size_t>::max();
    size_t Total = 0;
    for (size_t Term : Terms) {
      if (Term > Max - Total) {
        if (GraphWorkBudget)
          *GraphWorkBudget = 0;
        EvidenceBudgetExhausted = true;
        Complete = false;
        return false;
      }
      Total += Term;
    }
    return consumeEvidence(Total);
  };
  auto consumeEvidenceProduct = [&](size_t Count, size_t Cost) {
    if (Count != 0 && Cost > std::numeric_limits<size_t>::max() / Count) {
      if (GraphWorkBudget)
        *GraphWorkBudget = 0;
      EvidenceBudgetExhausted = true;
      Complete = false;
      return false;
    }
    return consumeEvidence(Count * Cost);
  };
  // Defined-at-point roots change how a reaching expression is reconstructed,
  // so their identity must be immutable for the lifetime of any shared memo
  // entry.  Build one conservative union for the whole rooted query batch: a
  // query can match only its own AllowedValues below, while encountering any
  // other exact producer merely stops expansion at a distinct named SSA root.
  // Index the fixed seven-field occurrence identity once instead of rescanning
  // every producer at every definition.  Each ordered lookup, retained key,
  // tree node and eventual destruction is charged before insertion.
  using DefinedOccurrenceRootKey =
      std::tuple<va_t, int, VnodeSpace, uint64_t, uint16_t,
                 ConstantAddressProvenance, va_t>;
  constexpr size_t DefinedOccurrenceRootKeyWork = 7;
  auto definedOccurrenceRootKey = [](va_t Addr, int Seq, const NdVar &Value) {
    return DefinedOccurrenceRootKey{Addr,
                                    Seq,
                                    Value.Space,
                                    Value.Offset,
                                    Value.Size,
                                    Value.Provenance,
                                    Value.AddressOwnerVA};
  };
  std::set<DefinedOccurrenceRootKey> DefinedOccurrenceRoots;
  bool DefinedOccurrenceRootsPrepared = false;
  const TargetRegInfo &TRI = getTargetRegInfo(CurrentImg->Arch);
  auto prepareDefinedOccurrenceRoots = [&] {
    if (DefinedOccurrenceRootsPrepared)
      return true;
    size_t UpperBound = 0;
    if (!consumeEvidence(Queries.size()))
      return false;
    for (const JumpTableValueQuery &Query : Queries) {
      if (!Query.UseDefinedAlternativesAsOccurrenceRoots)
        continue;
      if (Query.Alternatives.size() >
          std::numeric_limits<size_t>::max() - UpperBound) {
        if (GraphWorkBudget)
          *GraphWorkBudget = 0;
        EvidenceBudgetExhausted = true;
        Complete = false;
        return false;
      }
      UpperBound += Query.Alternatives.size();
    }
    if (!consumeEvidenceSum({Queries.size(), UpperBound, 2}))
      return false;
    for (const JumpTableValueQuery &Query : Queries) {
      if (!Query.UseDefinedAlternativesAsOccurrenceRoots)
        continue;
      for (const JumpTableValueOccurrence &Alternative : Query.Alternatives) {
        if (!Alternative.DefinedAtPoint)
          continue;
        NdVar Producer = Alternative.Value;
        if (Producer.isReg()) {
          if (!consumeEvidenceProduct(
                  2, orderedSetLookupWork(Graph.PointToOp.size())) ||
              !consumeEvidence(2))
            return false;
          const auto Point =
              Graph.findPoint({Alternative.Addr, Alternative.Seq});
          if (Point) {
            const auto [Block, Op] = *Point;
            const NdVar &Output = Graph.Blocks[Block].Ops[Op].Output;
            // A guard may observe AL after an EAX producer. Name the actual
            // complete definition once; resolveValue still slices its exact
            // written lane and checks every intervening definition. Do not
            // invent a narrow producer or equate it with the full register.
            if (Output.isReg() && Producer.Size < Output.Size &&
                Producer.Provenance == Output.Provenance &&
                Producer.AddressOwnerVA == Output.AddressOwnerVA &&
                TRI.isSubRegOf(Producer.Offset, Producer.Size, Output.Offset,
                               Output.Size))
              Producer = Output;
          }
        }
        const size_t Lookup =
            orderedSetLookupWork(DefinedOccurrenceRoots.size());
        if (!consumeEvidenceProduct(DefinedOccurrenceRootKeyWork, Lookup) ||
            !consumeEvidenceProduct(DefinedOccurrenceRootKeyWork, 2) ||
            !consumeEvidence())
          return false;
        DefinedOccurrenceRoots.insert(definedOccurrenceRootKey(
            Alternative.Addr, Alternative.Seq, Producer));
      }
    }
    DefinedOccurrenceRootsPrepared = true;
    return true;
  };
  auto namedResolverRoot = [&](uint16_t Size, std::string_view Prefix,
                               std::initializer_list<uint64_t> Fields,
                               bool Unresolved = false) -> ResolverValue {
    ResolverRootKey Root;
    return makeResolverRootKey(Root, Prefix, Fields, consumeEvidence,
                               &EvidenceBudgetExhausted)
               ? budgetedResolverRoot(Size, Root.view(), consumeEvidence,
                                      Unresolved)
               : ResolverValue{};
  };
  auto namedResolverTransform = [&](uint16_t Size, std::string_view Prefix,
                                    std::initializer_list<uint64_t> Fields,
                                    std::vector<ResolverValue> Inputs,
                                    std::optional<NdOp> Opcode =
                                        std::nullopt) -> ResolverValue {
    ResolverRootKey Root;
    return makeResolverRootKey(Root, Prefix, Fields, consumeEvidence,
                               &EvidenceBudgetExhausted)
               ? budgetedResolverTransform(Size, Root.view(), std::move(Inputs),
                                           Opcode, consumeEvidence)
               : ResolverValue{};
  };
  auto instructionIsGuarded = [&](va_t Addr) -> std::optional<bool> {
    if (!consumeEvidence(orderedSetLookupWork(Graph.InstructionGuards.size())))
      return std::nullopt;
    return Graph.InstructionGuards.count(Addr) != 0;
  };
  auto consumeProofPointLookup = [&] {
    constexpr size_t ProofPointKeyWork = 2;
    return consumeEvidenceProduct(ProofPointKeyWork,
                                  orderedSetLookupWork(Graph.PointToOp.size()));
  };
  auto consumeMemoLookup = [&](size_t KeyWork, size_t Count) {
    return consumeEvidenceProduct(KeyWork, orderedSetLookupWork(Count));
  };
  auto consumeMemoInsert = [&](size_t KeyWork, size_t Count) {
    // try_emplace performs its own ordered lookup after the preceding find.
    // Retain and eventually destroy every fixed-width key field, the mapped
    // optional state, and the tree node before allocating persistent memo
    // state.  The prepaid node lifetime also covers later clear/destruction.
    return consumeMemoLookup(KeyWork, Count) &&
           consumeEvidenceSum({KeyWork * 2, size_t{3}});
  };
  auto consumeImageInventoryProduct = [&](size_t Count, size_t Factor) {
    return consumeEvidenceProduct(Count, Factor);
  };
  auto consumeExecutableOwnerQuery = [&]() {
    // hasExecutableCodeOwnerAt resolves the mapped owner, exact section/code
    // identity, two import-stub spellings and the function-range inventories.
    // Pay the full worst-case helper traversal before entering it.
    return consumeImageInventoryProduct(CurrentImg->Segments.size(), 8) &&
           consumeImageInventoryProduct(CurrentImg->Sections.size(), 8) &&
           consumeImageInventoryProduct(CurrentImg->Imports.size(), 2) &&
           consumeImageInventoryProduct(CurrentImg->ImportStubRanges.size(),
                                        2) &&
           consumeEvidenceProduct(
               2, orderedSetLookupWork(CurrentImg->ImportStubIndices.size())) &&
           consumeEvidenceProduct(
               2,
               orderedSetLookupWork(CurrentImg->RuntimeFunctionAddrs.size())) &&
           consumeEvidence(orderedSetLookupWork(
               CurrentImg->VerifiedFunctionEntries.size())) &&
           consumeEvidence(CurrentImg->KnownCodeRanges.size()) &&
           consumeEvidence(CurrentImg->Symbols.size());
  };
  auto consumeObjectDataQuery = [&]() {
    // hasObjectDataProvenance performs a segment lookup, a section lookup and,
    // on Mach-O/fallback paths, another complete code/section classification.
    return consumeImageInventoryProduct(CurrentImg->Segments.size(), 4) &&
           consumeImageInventoryProduct(CurrentImg->Sections.size(), 4);
  };
  auto consumeRelocatedOwnerQuery = [&]() {
    // relocatedTargetBelongsToOwner scans both owner inventories and can issue
    // two executable-owner classifications for the selected owner.
    return consumeEvidenceSum(
               {CurrentImg->Segments.size(), CurrentImg->Sections.size()}) &&
           consumeExecutableOwnerQuery() && consumeExecutableOwnerQuery();
  };
  auto consumeSymbolNameLookup = [&](std::string_view Name) {
    if (!consumeEvidence(CurrentImg->Symbols.size()))
      return false;
    size_t SymbolBytes = 0;
    for (const Symbol &Sym : CurrentImg->Symbols) {
      if (Sym.Name.size() > std::numeric_limits<size_t>::max() - SymbolBytes)
        return consumeEvidence(std::numeric_limits<size_t>::max());
      SymbolBytes += Sym.Name.size();
    }
    return consumeEvidence(SymbolBytes) &&
           consumeEvidenceProduct(CurrentImg->Symbols.size(), Name.size());
  };
  if (!consumeEvidenceProduct(Graph.Blocks.size(), 3) || !consumeEvidence(2) ||
      !consumeEvidence(Graph.RootBlocks.size())) {
    if (QueryAnalysisComplete)
      std::fill(QueryAnalysisComplete->begin(), QueryAnalysisComplete->end(),
                false);
    return Results;
  }
  std::vector<bool> IsRootBlock(Graph.Blocks.size(), false);
  for (int Root : Graph.RootBlocks) {
    if (Root < 0 || Root >= static_cast<int>(IsRootBlock.size())) {
      Complete = false;
      if (QueryAnalysisComplete)
        std::fill(QueryAnalysisComplete->begin(), QueryAnalysisComplete->end(),
                  false);
      return Results;
    }
    IsRootBlock[Root] = true;
  }
  auto budgetedReachingDefIdx = [&](const std::vector<LowOp> &Ops, int FromIdx,
                                    const NdVar &Value) {
    for (int I = FromIdx; I >= 0; --I) {
      if (!consumeEvidence())
        return -1;
      const NdVar &Output = Ops[I].Output;
      if (Output.Space == Value.Space && Output.Offset == Value.Offset)
        return I;
    }
    return -1;
  };
  const llvm::ArrayRef<uint64_t> IntParamRegs =
      TRI.integerParamRegs(CurrentImg->abiFormat());
  const std::vector<TargetRegisterRange> CallPreservedRanges =
      TRI.callPreservedRanges(CurrentImg->abiFormat());
  auto callPreservesBytes = [&](const LowOp &Call, uint64_t Offset,
                                uint16_t Size) {
    if (Size > InvalidVA - Offset ||
        !consumeEvidence(CallPreservedRanges.size()))
      return false;
    // Go code keeps only the stack and frame pointers across a call, unless
    // the callee is a write barrier (callRegisterContractOf).
    const va_t Callee =
        Call.Opcode == NdOp::CALL && Call.NumInputs && Call.Inputs[0].isConst()
            ? Call.Inputs[0].Offset
            : InvalidVA;
    const CallRegisterContract Contract =
        callRegisterContractOf(*CurrentImg, CurrentFuncEntry, Callee);
    if (Contract != CallRegisterContract::Platform) {
      if (goContractKeptBytes(
              TRI, Contract, Offset, Size,
              goCallResultRegister(*CurrentImg, Contract, Callee)) >= Size)
        return true;
    } else if (std::any_of(CallPreservedRanges.begin(),
                           CallPreservedRanges.end(),
                           [&](const TargetRegisterRange &Range) {
                             return Range.Bytes <= InvalidVA - Range.Offset &&
                                    Offset >= Range.Offset &&
                                    Offset + Size <= Range.Offset + Range.Bytes;
                           })) {
      return true;
    }
    const auto Preserved = provedCalleePreservedGPRs(Call, consumeEvidence);
    return Preserved && callPreservesRegisterBytes(CurrentImg->Arch, *Preserved,
                                                   Offset, Size);
  };
  using LaneView = detail::ResolverLaneView;
  detail::ResolverLaneViews LaneViews(TRI);
  auto viewOf = [&](const NdVar &V) { return LaneViews.get(V); };
  auto sameContainer = [](const LaneView &A, const LaneView &B) {
    return A.Valid && B.Valid && A.Space == B.Space &&
           A.Container == B.Container;
  };

  auto importedCopyHasCallerCleanup = [&](const LowOp &Call) {
    // An ELF object's undefined C memcpy/memmove has no hidden result or
    // callee-popped arguments. The loader's callable extern identity and
    // this exact native CALL must agree: a local spelling, a data import,
    // an import-plus-addend or a mutable IAT slot supplies no such receipt.
    if (CurrentImg->Arch != Arch::X86 ||
        CurrentImg->Format != BinaryFormat::ELF || !CurrentImg->IsRelocatable ||
        CurrentImg->getPointerSize() != 4 || Call.Opcode != NdOp::CALL ||
        Call.NumInputs != 1 || !Call.Inputs[0].isConst() ||
        Call.Inputs[0].Size != 4 || Call.Addr > UINT32_MAX - 5 ||
        Call.Inputs[0].Offset > UINT32_MAX)
      return false;
    if (!consumeEvidence(orderedSetLookupWork(
            CurrentImg->ObjectExternFunctionEntries.size())) ||
        !CurrentImg->ObjectExternFunctionEntries.count(Call.Inputs[0].Offset))
      return false;
    if (!consumeEvidenceSum({orderedSetLookupWork(Insns.size()),
                             CurrentImg->Imports.size(),
                             CurrentImg->Segments.size(), 12}))
      return false;
    const auto It = Insns.find(Call.Addr);
    if (It == Insns.end())
      return false;
    const auto &Record = It->second;
    if (Record.Size != 5 || !Record.IsCall || Record.IsInstructionGuard ||
        Record.IsBranch || Record.IsRet || Record.IsOpaqueTerminator ||
        Record.IsResumableTerminator || Record.Ops.size() != 1 ||
        Record.Ops.front().Seq != Call.Seq)
      return false;
    const Import *Match = nullptr;
    for (const Import &Imp : CurrentImg->Imports)
      if (Imp.IATAddr == Call.Inputs[0].Offset) {
        if (Match)
          return false;
        Match = &Imp;
      }
    if (!Match || Match->IsDelayImport ||
        (Match->Name != "memcpy" && Match->Name != "memmove"))
      return false;
    const uint8_t *Bytes = CurrentImg->readVA(Call.Addr, 5);
    return Bytes && Bytes[0] == 0xe8 &&
           uint32_t(Call.Addr + 5 + readLE<uint32_t>(Bytes + 1)) ==
               Call.Inputs[0].Offset;
  };
  bool CheckedPhysicalEntry = false;
  std::optional<coff_loader::X86CxxPrologueCall> PhysicalEntry;
  auto physicalEntryAt =
      [&](const LowOp &Call) -> const coff_loader::X86CxxPrologueCall * {
    if (CurrentImg->Arch != Arch::X86 || !CurrentImg->isCOFF())
      return nullptr;
    if (!CheckedPhysicalEntry) {
      CheckedPhysicalEntry = true;
      const auto Check =
          [&]() -> std::optional<coff_loader::X86CxxPrologueCall> {
        if (!consumeEvidenceSum(
                {orderedSetLookupWork(Insns.size()),
                 orderedSetLookupWork(Graph.InsnToBlock.size())}))
          return std::nullopt;
        const auto EntryLocation = Graph.InsnToBlock.find(CurrentFuncEntry);
        if (EntryLocation == Graph.InsnToBlock.end())
          return std::nullopt;
        const auto &Entry = Graph.Blocks[EntryLocation->second];
        if (Entry.Start != CurrentFuncEntry || !Entry.Preds.empty())
          return std::nullopt;
        LowBlock Prefix;
        Prefix.StartAddr = Prefix.EndAddr = CurrentFuncEntry;
        auto Insn = Insns.find(CurrentFuncEntry);
        for (unsigned I = 0; I != 3; ++I, ++Insn) {
          if (Insn == Insns.end() || Insn->first != Prefix.EndAddr)
            return std::nullopt;
          const auto &Record = Insn->second;
          if (!Record.Size || Record.Size > InvalidVA - Record.Addr ||
              Record.Ops.size() > limits::ir::kMaxRegistrationSharedPrefixOps -
                                      Prefix.Ops.size() ||
              Prefix.Ops.size() > Entry.Ops.size() ||
              Record.Ops.size() > Entry.Ops.size() - Prefix.Ops.size() ||
              !consumeEvidenceProduct(Record.Ops.size() + 1, 3) ||
              !std::equal(Record.Ops.begin(), Record.Ops.end(),
                          Entry.Ops.begin() + Prefix.Ops.size()))
            return std::nullopt;
          Prefix.InstructionBoundaries.push_back(
              makeInstructionBoundary(Record, Prefix.Ops.size()));
          Prefix.Ops.insert(Prefix.Ops.end(), Record.Ops.begin(),
                            Record.Ops.end());
          Prefix.EndAddr = Record.Addr + Record.Size;
        }
        if (Prefix.Ops.empty() || Prefix.Ops.back().Opcode != NdOp::CALL)
          return std::nullopt;
        // The graph cache contains structural inputs, not mutable image
        // bytes. Even a failed physical check must be replayed next time.
        UsedCurrentImageEvidence = true;
        if (!consumeEvidence(Graph.RootBlocks.size()))
          return std::nullopt;
        for (int Root : Graph.RootBlocks)
          if (Graph.Blocks[Root].Start > Prefix.StartAddr &&
              Graph.Blocks[Root].Start < Prefix.EndAddr)
            return std::nullopt;
        size_t Work = 0;
        const size_t Limit = GraphWorkBudget
                                 ? *GraphWorkBudget
                                 : std::numeric_limits<size_t>::max();
        auto Result = getCheckedX86CxxPhysicalProloguePrefix(
            *CurrentImg, CurrentFuncEntry, Prefix, ProofRoots, Work, Limit);
        if (!consumeEvidence(Work))
          return std::nullopt;
        if (!Result && Work == Limit) {
          EvidenceBudgetExhausted = true;
          Complete = false;
        }
        return Result;
      };
      PhysicalEntry = Check();
    }
    return PhysicalEntry && PhysicalEntry->CallVA == Call.Addr ? &*PhysicalEntry
                                                               : nullptr;
  };
  std::map<std::pair<va_t, int>, std::optional<int64_t>> IndependentCallPops;
  auto independentCallPop = [&](const LowOp &Call) -> std::optional<int64_t> {
    if (CurrentImg->Arch != Arch::X86 ||
        (!CurrentImg->isCOFF() && CurrentImg->Format != BinaryFormat::ELF) ||
        CurrentImg->getPointerSize() != sizeof(uint32_t) ||
        Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
        !Call.Inputs[0].isConst() || Call.Inputs[0].Size != sizeof(uint32_t) ||
        Call.Output != NdVar::reg(TRI.IntReturnReg, sizeof(uint32_t)) ||
        Call.Seq != 0 || Call.ConsumesX87Argument || Call.X87ScratchSlots ||
        Call.X87ImportArguments ||
        Call.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Call.MemoryOrdering != NdMemoryOrdering::None ||
        (PhysicalEntry &&
         PhysicalEntry->Helper.contains(Call.Inputs[0].Offset)))
      return std::nullopt;
    if (usesAnalysisRecovery()) {
      UsedCurrentImageEvidence = true;
      return analysisCallStackDelta(Call);
    }
    // Both negative and positive answers depend on current caller/callee
    // bytes. The structural graph may be reused; no value batch may retain
    // this image-dependent result beyond the current query transaction.
    UsedCurrentImageEvidence = true;
    // Raw integer/callee graph builds have their own cumulative proof owner.
    // They cannot recursively start this optional returning-stack analysis
    // with a fresh value-query allowance. Normal queries after the scoped
    // build returns can use it, with no saved negative batch from that mode.
    if (SkipX87StackFixup)
      return std::nullopt;
    constexpr size_t KeyWork = 2;
    if (!consumeMemoLookup(KeyWork, IndependentCallPops.size()))
      return std::nullopt;
    const auto Key = std::make_pair(Call.Addr, Call.Seq);
    if (const auto It = IndependentCallPops.find(Key);
        It != IndependentCallPops.end())
      return It->second;
    if (!consumeMemoInsert(KeyWork, IndependentCallPops.size()))
      return std::nullopt;
    auto &Result = IndependentCallPops.emplace(Key, std::nullopt).first->second;
    if (!consumeEvidenceSum({orderedSetLookupWork(Insns.size()), 16}))
      return std::nullopt;
    const auto It = Insns.find(Call.Addr);
    if (It == Insns.end())
      return std::nullopt;
    const auto &Record = It->second;
    if (Record.Size != 5 || !Record.IsCall || Record.IsCond ||
        Record.IsIndirect || Record.IsBranch || Record.IsRet ||
        Record.IsOpaqueTerminator || Record.IsResumableTerminator ||
        Record.IsInstructionGuard || Record.IsNoReturnCall ||
        Record.Mode != InstructionMode::Default ||
        Record.TargetMode != LowInstructionTargetMode::Preserve ||
        Record.Immediate != Call.Inputs[0].Offset || Record.Ops.size() != 1 ||
        Record.Ops.front() != Call)
      return std::nullopt;
    size_t Work = 0;
    size_t Limit =
        GraphWorkBudget ? *GraphWorkBudget : std::numeric_limits<size_t>::max();
    if (hasCheckedX86RegistrationDirectCallBytes(
            *CurrentImg, Call.Addr, Call.Inputs[0].Offset, Work, Limit)) {
      Result = getCheckedX86IndependentCalleeStackPop(
          *CurrentImg, Call.Inputs[0].Offset, Work, Limit,
          AbsoluteRelocationRoots);
      if (!Result && Work < Limit) {
        if (!consumeEvidence(Work))
          return std::nullopt;
        Work = 0;
        // A scalar input fixed within this one physical caller block can
        // select an immutable tail-dispatch entry. The callee remains
        // unbounded in every other invocation; no synthetic CFG root is made.
        if (!consumeEvidenceSum({orderedSetLookupWork(Graph.InsnToBlock.size()),
                                 orderedSetLookupWork(Insns.size())}))
          return std::nullopt;
        const auto Location = Graph.InsnToBlock.find(Call.Addr);
        if (Location != Graph.InsnToBlock.end()) {
          const auto &Block = Graph.Blocks[Location->second];
          LowBlock Prefix;
          Prefix.StartAddr = Prefix.EndAddr = Block.Start;
          auto Source = Insns.find(Block.Start);
          size_t Count = 0;
          bool Valid = true;
          for (; Source != Insns.end() && Source->first <= Call.Addr;
               ++Source) {
            const auto &Insn = Source->second;
            if (Source->first != Prefix.EndAddr || !Insn.Size ||
                Insn.Size > InvalidVA - Insn.Addr || Count > Block.Ops.size() ||
                Insn.Ops.size() > Block.Ops.size() - Count ||
                !consumeEvidenceProduct(Insn.Ops.size() + 1, 3) ||
                !std::equal(Insn.Ops.begin(), Insn.Ops.end(),
                            Block.Ops.begin() + Count)) {
              Valid = false;
              break;
            }
            Prefix.InstructionBoundaries.push_back(
                makeInstructionBoundary(Insn, Prefix.Ops.size()));
            Prefix.Ops.insert(Prefix.Ops.end(), Insn.Ops.begin(),
                              Insn.Ops.end());
            Prefix.EndAddr = Insn.Addr + Insn.Size;
            Count += Insn.Ops.size();
          }
          if (!consumeEvidence(Graph.RootBlocks.size()))
            return std::nullopt;
          for (int Root : Graph.RootBlocks)
            if (Graph.Blocks[Root].Start > Prefix.StartAddr &&
                Graph.Blocks[Root].Start < Prefix.EndAddr)
              Valid = false;
          Limit = GraphWorkBudget ? *GraphWorkBudget
                                  : std::numeric_limits<size_t>::max();
          if (Valid && Prefix.EndAddr == Call.Addr + Record.Size)
            Result = getCheckedX86IndependentIndexedCallStackPop(
                *CurrentImg, Prefix, ProofRoots, Work, Limit);
        }
      }
    }
    if (!consumeEvidence(Work))
      return std::nullopt;
    if (!Result && Work == Limit) {
      EvidenceBudgetExhausted = true;
      Complete = false;
    }
    return Result;
  };
  auto callPreservesLane = [&](const LowOp &Call, const LaneView &Query) {
    if (!Query.Valid || Query.Begin > InvalidVA - Query.Container)
      return false;
    const uint64_t Begin = Query.Container + Query.Begin;
    if (Query.Size > InvalidVA - Begin)
      return false;
    const uint64_t End = Begin + Query.Size;
    const auto *Entry = physicalEntryAt(Call);
    // This helper is not an ordinary ABI callee at a later occurrence either.
    // Only the checked entry can project coordinates; other calls into the
    // known helper must forget its frame/result registers until a local
    // definition reestablishes them.
    const bool CallsPhysicalHelper =
        PhysicalEntry && Call.Opcode == NdOp::CALL && Call.NumInputs >= 1 &&
        Call.Inputs[0].isConst() &&
        PhysicalEntry->Helper.contains(Call.Inputs[0].Offset);
    if ((Entry || CallsPhysicalHelper) && Query.Space == VnodeSpace::REG)
      for (uint64_t Register :
           {TRI.StackPointer, TRI.FramePointer, TRI.IntReturnReg})
        if (Begin < Register + TRI.PointerSize && Register < End)
          return false;
    if (callPreservesBytes(Call, Begin, Query.Size))
      return true;
    return Query.Space == VnodeSpace::REG && Begin >= TRI.StackPointer &&
           End <= TRI.StackPointer + TRI.PointerSize &&
           (importedCopyHasCallerCleanup(Call) ||
            independentCallPop(Call) == 0);
  };

  // Whether a write reaches the queried lane: with its own bytes, or with the
  // ones above them that it clears.
  auto writesLane = [&](const LowOp &Def, const LaneView &Output,
                        const LaneView &Query) {
    if (!sameContainer(Output, Query))
      return false;
    const uint32_t OBegin = Output.Begin;
    const uint32_t OEnd = OBegin + Output.Size;
    const uint32_t QBegin = Query.Begin;
    const uint32_t QEnd = QBegin + Query.Size;
    const bool ZeroWrite =
        Def.Output.isReg() &&
        TRI.writeZeroExtends(Def.Output.Offset, Def.Output.Size);
    return (OBegin < QEnd && QBegin < OEnd) ||
           (ZeroWrite && QBegin >= OEnd && QEnd <= Output.ContainerSize) ||
           (ZeroWrite && OBegin == 0 && QBegin == 0 &&
            QEnd == Output.ContainerSize);
  };

  // A large function has more blocks than a walk has levels, and most of them
  // only pass a register on.  Past this depth those blocks cost no level: the
  // walk goes on where the value was set or where two of them meet.  The
  // conditions on the way narrow the value no longer.  Only the depth ends a
  // walk that no account pays for, so there every block costs one.
  const uint32_t PassedBlockDepth =
      MaxResolverDepth / limits::kJumpTablePassedBlockDepthDivisor;
  std::optional<std::vector<int>> BlockOrder;
  std::map<std::pair<uint64_t, uint16_t>,
           std::vector<detail::ResolverValueSource>>
      ValueSources;
  auto valueSource =
      [&](int Block, const NdVar &V,
          const LaneView &Query) -> std::optional<detail::ResolverValueSource> {
    if (!consumeEvidence(orderedSetLookupWork(ValueSources.size())))
      return std::nullopt;
    const std::pair<uint64_t, uint16_t> Lane{V.Offset, V.Size};
    auto Known = ValueSources.find(Lane);
    if (Known == ValueSources.end()) {
      if (!BlockOrder)
        BlockOrder = detail::resolverBlockOrder(Graph.Blocks, Graph.RootBlocks,
                                                consumeEvidence);
      if (!BlockOrder)
        return std::nullopt;
      const auto Writes = [&](int At) -> std::optional<bool> {
        const std::vector<LowOp> &Ops = Graph.Blocks[At].Ops;
        for (int I = static_cast<int>(Ops.size()); I > 0;) {
          const std::optional<int> Previous = Graph.Definitions.previous(
              At, Ops, I, V, Query, TRI, LaneViews, consumeEvidence);
          if (!Previous)
            return std::nullopt;
          I = *Previous;
          if (I < 0)
            break;
          const LowOp &Def = Ops[I];
          if (writesLane(Def, viewOf(Def.Output), Query) ||
              ((Def.Opcode == NdOp::CALL || Def.Opcode == NdOp::INDIR_CALL) &&
               !callPreservesLane(Def, Query)))
            return true;
        }
        return false;
      };
      auto Sources = detail::resolverValueSources(
          Graph.Blocks, *BlockOrder, IsRootBlock, Writes, consumeEvidence);
      if (!Sources)
        return std::nullopt;
      Known = ValueSources.emplace(Lane, std::move(*Sources)).first;
    }
    return Known->second[Block];
  };

  using LaneKey = std::tuple<int, int, uint8_t, uint64_t, uint16_t>;
  constexpr size_t LaneKeyWork = 5;
  using ValueKey =
      std::tuple<int, int, uint8_t, uint64_t, uint16_t, bool, bool>;
  constexpr size_t ValueKeyWork = 7;
  using MemoryKey =
      std::tuple<int, int, uint64_t, int64_t, uint16_t, bool, bool>;

  using ResolverWalks = detail::ResolverPendingWalks;
  using ResolverPendingRange = ResolverWalks::Pending;
  ResolverWalks Walks;

  // A disengaged memo value is the single prepaid Active state.  Reusing the
  // same map node for the completed result avoids allocating an Active-set node
  // and then a second memo node after the shared allowance has been consumed.
  struct ResolverMemoEntry {
    std::optional<ResolverResult> Result;
    uint64_t Generation = 0;
    ResolverPendingRange Pending;
  };
  // Pending results are reusable only while their skipped activations live.
  // Keep the existing shared generation guard for context-free Cycle results:
  // value and memory walks recurse into each other, and explicit memory-context
  // resets must also retire unanchored cycles in the value memo. Concrete
  // results with no pending activations retain their ordinary batch lifetime.
  uint64_t ResolverMemoGeneration = 0;
  // A result that depended on a closed walk must be recomputed. Its first
  // writer still belongs to the same block, prefix and lane in this frozen
  // graph. Keep just that scan result, not its interpretation or proof.
  struct ValueMemoEntry {
    ResolverMemoEntry Walk;
    std::optional<int> FirstWriter;
  };
  ResolverBlockMemo<ValueKey, ValueMemoEntry> ValueMemo;
  ResolverBlockMemo<MemoryKey, ResolverMemoEntry> MemoryMemo;
  std::map<LaneKey, std::optional<bool>> FrameAddressTaintMemo;
  // Lookups that met a walk still in progress.  A false whose walk met none
  // is final and stays cached; one that met any may still turn true once the
  // ancestor finds a frame seed on another arm.
  size_t FrameAddressTaintPendingHits = 0;
  std::vector<decltype(FrameAddressTaintMemo)::iterator> PendingFrameLanes;
  // Remaining taint-walk steps for this candidate's whole private-frame audit.
  // A dispatch that is not the spilled-GOT shape can drive the walk for
  // millions of steps; cutting it off here keeps that branch unresolved
  // rather than spending the general evidence budget on it.
  size_t PrivateFrameTaintWork = limits::kMaxJumpTablePrivateFrameTaintWork;
  bool QueryResolverAnalysisIncomplete = false;
  bool QueryResolverDepthExceeded = false;
  auto markResolverDepthIncomplete = [&] {
    QueryResolverAnalysisIncomplete = true;
    QueryResolverDepthExceeded = true;
  };
  bool ResolvingPredicate = false;

  std::function<ResolverResult(int, int, const NdVar &, unsigned)> resolveValue;
  std::function<ResolverResult(int, int, uint64_t, int64_t, uint16_t, bool,
                               unsigned)>
      resolveMemory;
  const JumpTableValueQuery *ActiveFrameMemoryQuery = nullptr;
  const JumpTableValueQuery *ActiveValueQuery = nullptr;
  std::optional<bool> MemoOccurrenceRootMode;
  std::optional<bool> MemoPrivateFrameCallMode;
  std::optional<bool> MemoScalarConstantFoldMode;
  std::optional<bool> MemoFrameReadMode;
  bool AllowFrameReadObservations = false;
  std::optional<bool> MemoTaintMode;
  bool ResolvingTaint = false;
  std::optional<ResolverPredicateMode> MemoEdgeConstraintMode;
  const std::vector<JumpTableEdgeFact> *MemoTableEdges = nullptr;
  // These relations find the one constant themselves. Every other relation
  // compares with alternatives the query names.
  auto discoversConstant = [](JumpTableValueRelation Relation) {
    return Relation == JumpTableValueRelation::ConstantAddress ||
           Relation == JumpTableValueRelation::ConstantNumber;
  };
  auto predicateMode = [&](const JumpTableValueQuery *Query) {
    if (Query &&
        (Query->Relation == JumpTableValueRelation::JoinedUnsignedFeasibleSet ||
         Query->Relation == JumpTableValueRelation::GuardedUnsignedLessThan))
      return ResolverPredicateMode::Joined;
    if (Query && Query->Relation == JumpTableValueRelation::UnsignedFeasibleSet)
      return ResolverPredicateMode::Unsigned;
    // A discovered constant is a structural match of one value. An edge
    // constraint wraps that value and can only make an equal arm look
    // different, while walking every equality predicate in a dispatch loop
    // exhausts the proof before the constant's own copies are joined.
    if (Query && (Query->Relation == JumpTableValueRelation::MustEqual ||
                  discoversConstant(Query->Relation)))
      return ResolverPredicateMode::Unconstrained;
    return ResolverPredicateMode::Equality;
  };

  auto constantValue = [&](const NdVar &V) -> ResolverResult {
    if (!V.isConst() || V.Size == 0)
      return resolverInvalid();
    return resolverValue(budgetedResolverConstant(
        V.Offset, V.Size, V.Provenance, V.AddressOwnerVA, consumeEvidence));
  };
  auto resolveOperand = [&](int Block, int Before, const NdVar &V,
                            unsigned Depth) -> ResolverResult {
    return V.isConst() ? constantValue(V)
                       : resolveValue(Block, Before, V, Depth);
  };
  // Reconstruct a predicate's operands without recursively requesting other
  // CFG edge predicates. Otherwise a guard on an unrelated loop-carried lane
  // can re-enter the value being filtered and cache a temporary cycle root as
  // that value's comparison operand. Keep the two value/memory memo modes
  // distinct: an unfiltered predicate reconstruction must not replace the
  // path-constrained value used to prove a dispatch domain.
  auto resolvePredicate = [&](int Block, int Before, const NdVar &V,
                              unsigned Depth) -> ResolverResult {
    llvm::SaveAndRestore<bool> PredicateScope(ResolvingPredicate, true);
    return resolveOperand(Block, Before, V, Depth);
  };
  auto applyNumericOperandRole = [&](const LowOp &Use, unsigned InputIndex,
                                     ResolverResult Result) -> ResolverResult {
    if (Result.Kind != ResolverResultKind::Value ||
        !isNumericConstantOperand(Use.Opcode, InputIndex) ||
        !isRoleNeutralNumericOccurrence(Result.Value))
      return Result;
    // COPY deliberately transports an encoded immediate without deciding
    // whether its bits are a pointer.  Once that value reaches a numeric LowIR
    // operand, classify this use exactly as LiftState::emit and MedPropagation
    // do.  Clone only Unknown: loader-authenticated address/fragment roles are
    // immutable and therefore cannot impersonate a modulo reciprocal.
    return resolverValue(budgetedResolverConstant(
        Result.Value->Constant, Result.Value->Size,
        ConstantAddressProvenance::Scalar, InvalidVA, consumeEvidence));
  };
  // Whether a value is a register at an entry of the graph, or a part of one.
  auto isEntryRegister = [](const ResolverValue &Value) {
    const ResolverValueExpr *Root = Value.get();
    if (Root && Root->K == ResolverValueExpr::Kind::Slice)
      Root = Root->Input.get();
    return Root && Root->K == ResolverValueExpr::Kind::Root &&
           Root->Root.starts_with("L:");
  };
  std::function<bool(const ResolverValue &, const ResolverValue &, unsigned)>
      sameResolverValueForEdge = [&](const ResolverValue &A,
                                     const ResolverValue &B,
                                     unsigned Depth) -> bool {
    if (Depth > MaxResolverDepth) {
      markResolverDepthIncomplete();
      return false;
    }
    if (!consumeEvidence())
      return false;
    if (A == B)
      return true;
    // A constraint narrows the paths on which its input is feasible, without
    // changing that input's bits. Match the lane beneath existing constraints
    // when applying another edge predicate, while retaining the constrained
    // graph as the value to refine.
    if (A && A->K == ResolverValueExpr::Kind::Constraint && A->Input &&
        A->Input->Size == A->Size)
      return sameResolverValueForEdge(A->Input, B, Depth + 1);
    if (B && B->K == ResolverValueExpr::Kind::Constraint && B->Input &&
        B->Input->Size == B->Size)
      return sameResolverValueForEdge(A, B->Input, Depth + 1);
    // Predicate reconstruction omits earlier edge filters, so it can fold
    // a join to a live-in while the use retains differently constrained
    // arms. An unnamed merge is the union of what the two sides of one check
    // leave of the checked value, whatever that value is. Match only if every
    // arm still carries the exact value. Keep the original merge (and all its
    // path constraints) for the proof.
    if (A && B && B->K == ResolverValueExpr::Kind::Merge &&
        A->Size == B->Size && !B->Inputs.empty() &&
        (B->Root.empty()
             ? A->K != ResolverValueExpr::Kind::Merge || !A->Root.empty()
             : isEntryRegister(A)))
      return std::all_of(B->Inputs.begin(), B->Inputs.end(),
                         [&](const ResolverValue &Arm) {
                           return sameResolverValueForEdge(A, Arm, Depth + 1);
                         });
    // A named predecessor merge is the same block-entry lane throughout one
    // immutable graph snapshot even when two recursive reconstructions have
    // accumulated a different prefix of its back-edge arms.  The symbolic
    // resolver already keys its selectors by this root; use that same exact
    // identity when relating a terminal TEST to the value on its outgoing
    // edge.
    if (A && B && A->K == ResolverValueExpr::Kind::Merge &&
        B->K == ResolverValueExpr::Kind::Merge && A->Size == B->Size &&
        !A->Root.empty() && A->Root.size() == B->Root.size() &&
        budgetedResolverRootsEqual(A->Root, B->Root, consumeEvidence))
      return true;
    // The same complete LowIR definition produces one runtime value even if
    // predicate reconstruction and the queried edge reached that definition
    // through different loop-prefix approximations. Only T roots name the
    // exact output of one instruction; projected and synthetic transforms
    // retain their structural comparison below.
    if (A && B && A->K == ResolverValueExpr::Kind::Transform &&
        B->K == ResolverValueExpr::Kind::Transform && A->Size == B->Size &&
        A->HasOpcode && B->HasOpcode && A->Opcode == B->Opcode &&
        A->Root.starts_with("T:") && A->Root.size() == B->Root.size() &&
        budgetedResolverRootsEqual(A->Root, B->Root, consumeEvidence))
      return true;
    if (!A || !B || A->K != B->K || A->Size != B->Size ||
        A->SliceOffset != B->SliceOffset || A->Constant != B->Constant ||
        A->Provenance != B->Provenance ||
        A->AddressOwnerVA != B->AddressOwnerVA || A->Opcode != B->Opcode ||
        A->HasOpcode != B->HasOpcode ||
        A->ConstraintKind != B->ConstraintKind ||
        A->ScalarModelOrigin != B->ScalarModelOrigin ||
        A->Inputs.size() != B->Inputs.size() ||
        !budgetedResolverRootsEqual(A->Root, B->Root, consumeEvidence) ||
        !sameResolverValueForEdge(A->Input, B->Input, Depth + 1))
      return false;
    for (size_t I = 0; I < A->Inputs.size(); ++I)
      if (!sameResolverValueForEdge(A->Inputs[I], B->Inputs[I], Depth + 1))
        return false;
    return true;
  };

  // Inspect only an exact, unguarded local producer and transparent boolean
  // transports. An unsupported shape cannot constrain this query, regardless
  // of the values of its operands. Unknown producers keep the complete walk.
  auto predicateCannotFilter = [&](int Block, int Before, NdVar V,
                                   ResolverPredicateMode Mode) {
    const auto &B = Graph.Blocks[Block];
    while (V.Size == 1) {
      if (V.isConst())
        return true;
      if (!V.isReg() && !V.isTemp())
        return false;
      const auto Position = Graph.Definitions.previous(
          Block, B.Ops, Before, V, viewOf(V), TRI, LaneViews, consumeEvidence);
      if (!Position || *Position < 0)
        return false;
      const LowOp &Def = B.Ops[*Position];
      if (Def.Output.Space != V.Space || Def.Output.Offset != V.Offset ||
          Def.Output.Size != V.Size)
        return false;
      const auto Guarded = instructionIsGuarded(Def.Addr);
      if (!Guarded || *Guarded)
        return false;
      switch (Def.Opcode) {
      case NdOp::BOOL_AND:
      case NdOp::BOOL_OR:
      case NdOp::BOOL_XOR:
      case NdOp::INT_SLESS:
      case NdOp::INT_SLESSEQUAL:
      case NdOp::INT_LESS:
      case NdOp::INT_LESSEQUAL:
        return !resolverPredicateCanFilter(Def.Opcode, Mode);
      case NdOp::COPY:
      case NdOp::BOOL_NOT:
        if (Def.NumInputs != 1 || Def.Inputs[0].Size != 1)
          return false;
        V = Def.Inputs[0];
        Before = *Position;
        break;
      default:
        return false;
      }
    }
    return false;
  };

  // A merged wide register can contain only zero-extended narrow values even
  // though extension distributes over merges and constraints. Check every
  // arm before relating a narrow comparison to that complete wide value.
  auto hasZeroUpperBytes = [&](const ResolverValue &Value, uint16_t LowSize) {
    std::map<const ResolverValueExpr *, bool> Memo;
    std::function<bool(const ResolverValue &, unsigned)> Visit =
        [&](const ResolverValue &Node, unsigned Depth) -> bool {
      if (Depth > MaxResolverDepth) {
        markResolverDepthIncomplete();
        return false;
      }
      if (!consumeEvidence(8) || !Node || Node->Size == 0 ||
          Node->Size > sizeof(uint64_t))
        return false;
      if (Node->Size <= LowSize)
        return true;
      if (!consumeEvidence(orderedSetLookupWork(Memo.size())))
        return false;
      if (const auto It = Memo.find(Node.get()); It != Memo.end())
        return It->second;
      bool Result = false;
      if (Node->K == ResolverValueExpr::Kind::Zero)
        Result = true;
      else if (Node->K == ResolverValueExpr::Kind::Constant)
        Result = (Node->Constant & ~resolverWidthMask(LowSize)) == 0;
      else if ((Node->K == ResolverValueExpr::Kind::Constraint ||
                Node->K == ResolverValueExpr::Kind::ZeroExtend) &&
               Node->Input && Node->Input->Size <= Node->Size)
        Result = Visit(Node->Input, Depth + 1);
      else if (Node->K == ResolverValueExpr::Kind::Merge &&
               !Node->Inputs.empty()) {
        Result = true;
        for (const ResolverValue &Arm : Node->Inputs)
          if (!Arm || Arm->Size != Node->Size || !Visit(Arm, Depth + 1)) {
            Result = false;
            break;
          }
      }
      if (!consumeEvidence(orderedSetLookupWork(Memo.size()) + 5))
        return false;
      Memo.emplace(Node.get(), Result);
      return Result;
    };
    return Visit(Value, 0);
  };

  // Exact equality and unsigned-order predicates filter the lane they compare.
  // Keep that relation on CFG edges and SELECT arms: a loop's checked index
  // must not regain out-of-range values through its predecessor merge.
  // Boolean predicates retain their actual polarity. A conjunction may
  // refine one value successively; a disjunction is the union of both arms.
  // An unknown arm therefore keeps the entire incoming value. These extra
  // constraints belong to the joined-guard query, whose symbolic owner keeps
  // predecessor predicates separate. Ordinary mask/group queries retain their
  // existing domain/publication protocol.
  // What a boolean evaluates to once another is known, where that decides it.
  std::function<std::optional<bool>(const ResolverValue &,
                                    const ResolverValue &, bool, unsigned)>
      booleanGiven;
  booleanGiven = [&](const ResolverValue &Expression,
                     const ResolverValue &Known, bool KnownValue,
                     unsigned Depth) -> std::optional<bool> {
    if (!Expression || Depth > MaxResolverDepth || !consumeEvidence())
      return std::nullopt;
    if (sameResolverValueForEdge(Expression, Known, 0))
      return KnownValue;
    if (Expression->K != ResolverValueExpr::Kind::Transform ||
        !Expression->HasOpcode)
      return std::nullopt;
    if (Expression->Opcode == NdOp::BOOL_NOT &&
        Expression->Inputs.size() == 1) {
      const auto Input =
          booleanGiven(Expression->Inputs[0], Known, KnownValue, Depth + 1);
      return Input ? std::optional<bool>(!*Input) : std::nullopt;
    }
    if ((Expression->Opcode != NdOp::BOOL_AND &&
         Expression->Opcode != NdOp::BOOL_OR) ||
        Expression->Inputs.size() != 2)
      return std::nullopt;
    const bool Absorbing = Expression->Opcode == NdOp::BOOL_OR;
    const auto Left =
        booleanGiven(Expression->Inputs[0], Known, KnownValue, Depth + 1);
    if (Left == Absorbing)
      return Absorbing;
    const auto Right =
        booleanGiven(Expression->Inputs[1], Known, KnownValue, Depth + 1);
    if (Right == Absorbing)
      return Absorbing;
    return Left && Right ? std::optional<bool>(!Absorbing) : std::nullopt;
  };

  // The constant a value is on every path. A register set before a loop is a
  // merge of merges of that one constant wherever paths of the loop meet.
  auto constantOnEveryPath = [&](const ResolverValue &Value) -> ResolverValue {
    if (!Value || Value->K == ResolverValueExpr::Kind::Constant)
      return Value;
    if (Value->K != ResolverValueExpr::Kind::Merge ||
        Value->ContainsUnresolvedDependencies)
      return {};
    ResolverValue Constant;
    std::set<const ResolverValueExpr *> Seen;
    std::vector<const ResolverValueExpr *> Pending{Value.get()};
    while (!Pending.empty()) {
      const ResolverValueExpr *Merge = Pending.back();
      Pending.pop_back();
      if (!consumeEvidence(orderedSetLookupWork(Seen.size()) + 1))
        return {};
      if (!Seen.insert(Merge).second)
        continue;
      if (Merge->Inputs.empty() || !consumeEvidence(Merge->Inputs.size()))
        return {};
      for (const ResolverValue &Arm : Merge->Inputs) {
        if (Arm && Arm->K == ResolverValueExpr::Kind::Merge) {
          Pending.push_back(Arm.get());
          continue;
        }
        if (!Arm || Arm->K != ResolverValueExpr::Kind::Constant ||
            (Constant &&
             (Arm->Constant != Constant->Constant ||
              Arm->Size != Constant->Size ||
              Arm->Provenance != Constant->Provenance ||
              Arm->AddressOwnerVA != Constant->AddressOwnerVA ||
              Arm->ScalarModelOrigin != Constant->ScalarModelOrigin)))
          return {};
        Constant = Arm;
      }
    }
    return Constant;
  };

  // The part of the value on an edge that a fact about the edge names: all of
  // it, what it zero-extends, or its low bytes where the others are zero. A
  // fact that names nothing in the value leaves the lane empty, and one whose
  // comparison did not finish gives no lane.
  struct EdgeLane {
    ResolverValue Value;
    bool ZeroExtended = false;
  };
  auto namedEdgeLane = [&](const ResolverValue &Named,
                           const ResolverValue &Carried,
                           bool MatchLowBytes) -> std::optional<EdgeLane> {
    if (Named->Size == Carried->Size &&
        sameResolverValueForEdge(Named, Carried, 0))
      return EdgeLane{Carried};
    // The branch checks the narrow register before its architectural zero
    // extension. Constrain that exact lane, then re-extend it for the use.
    if (Carried->K == ResolverValueExpr::Kind::ZeroExtend && Carried->Input &&
        Named->Size == Carried->Input->Size &&
        sameResolverValueForEdge(Named, Carried->Input, 0))
      return EdgeLane{Carried->Input, /*ZeroExtended=*/true};
    if (!MatchLowBytes || Named->Size >= Carried->Size ||
        !hasZeroUpperBytes(Carried, Named->Size))
      return EdgeLane{};
    const ResolverValue Low =
        resolverSlice(Carried, 0, Named->Size, consumeEvidence,
                      &QueryResolverAnalysisIncomplete);
    if (!Low)
      return std::nullopt;
    // The low lane identifies the compared value, and every incoming arm has
    // zero high bytes. Apply an unsigned constraint to the original wide graph
    // so none of its existing path predicates are discarded.
    return sameResolverValueForEdge(Named, Low, 0) ? EdgeLane{Carried}
                                                   : EdgeLane{};
  };
  // Whether the value on an edge is the low bytes of the wider value a fact
  // names. A number that fits those bytes is then the number they hold.
  auto carriesLowBytes = [&](const ResolverValue &Named,
                             const ResolverValue &Carried) {
    if (Named->Size <= Carried->Size)
      return false;
    const ResolverValue Low =
        resolverSlice(Named, 0, Carried->Size, consumeEvidence,
                      &QueryResolverAnalysisIncomplete);
    return Low && sameResolverValueForEdge(Low, Carried, 0);
  };
  auto constrainedLane = [&](const ResolverValue &Constrained,
                             const EdgeLane &Lane,
                             uint16_t Size) -> ResolverResult {
    ResolverValue Result = Constrained;
    if (Lane.ZeroExtended && Result)
      Result = resolverExtend(Result, Size, /*Signed=*/false, consumeEvidence,
                              &QueryResolverAnalysisIncomplete);
    return Result ? resolverValue(std::move(Result)) : resolverInvalid();
  };

  std::function<ResolverResult(ResolverResult, ResolverResult, bool, unsigned)>
      constrainPredicate;
  constrainPredicate = [&](ResolverResult Value, ResolverResult Condition,
                           bool Taken, unsigned Depth) -> ResolverResult {
    const auto Mode = predicateMode(ActiveValueQuery);
    const bool JoinedGuard = Mode == ResolverPredicateMode::Joined;
    if (Depth > MaxResolverDepth || (JoinedGuard && !consumeEvidence())) {
      QueryResolverAnalysisIncomplete = true;
      QueryResolverDepthExceeded |= Depth > MaxResolverDepth;
      return resolverInvalid();
    }
    if (Value.Kind != ResolverResultKind::Value || !Value.Value ||
        Condition.Kind != ResolverResultKind::Value || !Condition.Value)
      return Value;
    ResolverValue Predicate = Condition.Value;
    while (Predicate && Predicate->K == ResolverValueExpr::Kind::Transform &&
           Predicate->HasOpcode && Predicate->Opcode == NdOp::BOOL_NOT &&
           Predicate->Inputs.size() == 1) {
      if (!consumeEvidence() || ++Depth > MaxResolverDepth) {
        QueryResolverAnalysisIncomplete = true;
        QueryResolverDepthExceeded |= Depth > MaxResolverDepth;
        return resolverInvalid();
      }
      Taken = !Taken;
      Predicate = Predicate->Inputs.front();
    }
    // A conditional compare keeps the earlier flag when its condition fails.
    // ARM's `cmp a, #n; cmpls b, #m; bhs` runs the second compare whenever the
    // first flag has the outcome this edge needs, so reaching the edge with
    // that flag unchanged is impossible and the compare alone decides it.
    if (Predicate && Predicate->K == ResolverValueExpr::Kind::Merge &&
        Predicate->SelectCondition && Predicate->Inputs.size() == 2) {
      if (booleanGiven(Predicate->SelectCondition, Predicate->Inputs[1], Taken,
                       Depth + 1) != true)
        return Value;
      return constrainPredicate(std::move(Value),
                                resolverValue(Predicate->Inputs[0]), Taken,
                                Depth + 1);
    }
    if (Predicate && Predicate->K == ResolverValueExpr::Kind::Transform &&
        Predicate->HasOpcode && Predicate->Inputs.size() == 2 && JoinedGuard &&
        (Predicate->Opcode == NdOp::BOOL_AND ||
         Predicate->Opcode == NdOp::BOOL_OR)) {
      const bool Conjunction = Taken == (Predicate->Opcode == NdOp::BOOL_AND);
      ResolverResult Left = constrainPredicate(
          Value, resolverValue(Predicate->Inputs[0]), Taken, Depth + 1);
      if (Conjunction)
        return constrainPredicate(Left, resolverValue(Predicate->Inputs[1]),
                                  Taken, Depth + 1);
      ResolverResult Right = constrainPredicate(
          Value, resolverValue(Predicate->Inputs[1]), Taken, Depth + 1);
      if (Left.Kind != ResolverResultKind::Value ||
          Right.Kind != ResolverResultKind::Value || !Left.Value ||
          !Right.Value || !consumeEvidence(8))
        return resolverInvalid();
      // Avoid inventing a new identity for an unrelated predicate. Besides
      // bounding growth, this preserves a later guard's exact lane match.
      if (Left.Value == Value.Value || Right.Value == Value.Value)
        return Value;
      // This is a logical union, not a named CFG predecessor choice. An
      // anonymous merge keeps its selector independent of every other union.
      return resolverValue(budgetedResolverMerge(
          Value.Value->Size, "", {Left.Value, Right.Value}, consumeEvidence));
    }
    if (!Predicate || Predicate->K != ResolverValueExpr::Kind::Transform ||
        !Predicate->HasOpcode ||
        !resolverPredicateCanFilter(Predicate->Opcode, Mode) ||
        Predicate->Inputs.size() != 2)
      return Value;
    const ResolverValue &Left = Predicate->Inputs[0];
    const ResolverValue &Right = Predicate->Inputs[1];
    ResolverValue Compared, Constant;
    bool ConstantOnLeft = false;
    if (Left && Left->K == ResolverValueExpr::Kind::Constant) {
      Constant = Left;
      Compared = Right;
      ConstantOnLeft = true;
    } else if (Right && Right->K == ResolverValueExpr::Kind::Constant) {
      Constant = Right;
      Compared = Left;
    } else if (JoinedGuard) {
      // RISC-V compares registers only, and a loop keeps the number of its
      // checks in one it sets once.
      if ((Constant = constantOnEveryPath(Left))) {
        Compared = Right;
        ConstantOnLeft = true;
      } else if ((Constant = constantOnEveryPath(Right))) {
        Compared = Left;
      }
    }
    // At one width, carry((x - end) + count) with 0 < count <= end
    // requires the subtraction to wrap. The edge therefore admits exactly
    // end - count <= x < end. Constrain the original lane, not a later
    // rebased selector: its own arithmetic and every join still need proof.
    if (Predicate->Opcode == NdOp::INT_CARRY) {
      if (!Taken || !Compared || !Constant || !Constant->Constant ||
          Constant->Provenance != ConstantAddressProvenance::Scalar ||
          Constant->Size != Compared->Size ||
          Compared->Size != Value.Value->Size ||
          Compared->K != ResolverValueExpr::Kind::Transform ||
          !Compared->HasOpcode || Compared->Opcode != NdOp::INT_SUB ||
          Compared->Inputs.size() != 2)
        return Value;
      const auto &Lane = Compared->Inputs[0];
      const auto &End = Compared->Inputs[1];
      if (!Lane || !End || Lane->Size != Compared->Size ||
          End->Size != Compared->Size ||
          End->K != ResolverValueExpr::Kind::Constant ||
          End->Provenance != ConstantAddressProvenance::Scalar ||
          End->Constant < Constant->Constant ||
          !sameResolverValueForEdge(Lane, Value.Value, 0))
        return Value;
      auto Lower = budgetedResolverConstraint(
          Value.Value, End->Constant - Constant->Constant,
          ResolverConstraintKind::UnsignedGreaterOrEqual, consumeEvidence);
      if (!Lower)
        return resolverInvalid();
      auto Both = budgetedResolverConstraint(
          Lower, End->Constant, ResolverConstraintKind::UnsignedLessThan,
          consumeEvidence);
      return Both ? resolverValue(Both) : resolverInvalid();
    }
    // Integer predicates compare at the common input width, as in
    // symbolizeJumpTableIntegerOperation. Extend only the scalar immediate;
    // a narrow register predicate still cannot constrain a wider index.
    if (Compared && Constant && Constant->Size < Compared->Size &&
        Constant->Provenance == ConstantAddressProvenance::Scalar) {
      Constant =
          resolverExtend(Constant, Compared->Size, /*Signed=*/false,
                         consumeEvidence, &QueryResolverAnalysisIncomplete);
      if (!Constant)
        return resolverInvalid();
    }
    if (Compared && Compared->K == ResolverValueExpr::Kind::Transform &&
        Compared->HasOpcode &&
        (Compared->Opcode == NdOp::INT_AND ||
         Compared->Opcode == NdOp::INT_OR) &&
        Compared->Inputs.size() == 2 &&
        sameResolverValueForEdge(Compared->Inputs[0], Compared->Inputs[1], 0))
      Compared = Compared->Inputs[0];
    // CMP lane,0 may materialize lane-0 before testing its zero flag.
    // This identity preserves the complete lane only at the same width.
    if (Compared && Compared->K == ResolverValueExpr::Kind::Transform &&
        Compared->HasOpcode && Compared->Opcode == NdOp::INT_SUB &&
        Compared->Inputs.size() == 2 && Compared->Inputs[0] &&
        Compared->Inputs[1] && Compared->Inputs[0]->Size == Compared->Size &&
        Compared->Inputs[1]->Size == Compared->Size &&
        Compared->Inputs[1]->K == ResolverValueExpr::Kind::Constant &&
        Compared->Inputs[1]->Provenance == ConstantAddressProvenance::Scalar &&
        Compared->Inputs[1]->Constant == 0)
      Compared = Compared->Inputs[0];
    // At the same width, (x - c) == 0 is exactly x == c, including
    // modular wraparound. This includes a CMP zero flag in every predicate
    // query mode; unlike ordering, the identity needs no no-wrap assumption.
    if (Compared && Constant &&
        (Predicate->Opcode == NdOp::INT_EQUAL ||
         Predicate->Opcode == NdOp::INT_NOTEQUAL) &&
        Constant->K == ResolverValueExpr::Kind::Constant &&
        Constant->Provenance == ConstantAddressProvenance::Scalar &&
        Constant->Constant == 0 && Constant->Size == Compared->Size &&
        Compared->K == ResolverValueExpr::Kind::Transform &&
        Compared->HasOpcode && Compared->Opcode == NdOp::INT_SUB &&
        Compared->Inputs.size() == 2 && Compared->Inputs[0] &&
        Compared->Inputs[1] && Compared->Inputs[0]->Size == Compared->Size &&
        Compared->Inputs[1]->Size <= Compared->Size &&
        Compared->Inputs[1]->K == ResolverValueExpr::Kind::Constant &&
        Compared->Inputs[1]->Provenance == ConstantAddressProvenance::Scalar) {
      Constant = Compared->Inputs[1];
      if (Constant->Size < Compared->Size)
        Constant =
            resolverExtend(Constant, Compared->Size, /*Signed=*/false,
                           consumeEvidence, &QueryResolverAnalysisIncomplete);
      if (!Constant)
        return resolverInvalid();
      Compared = Compared->Inputs[0];
    }
    if (!Compared || !Constant ||
        Constant->Provenance != ConstantAddressProvenance::Scalar)
      return Value;
    if (Constant->Size != Compared->Size)
      return Value;
    std::optional<EdgeLane> Lane =
        namedEdgeLane(Compared, Value.Value, JoinedGuard);
    if (!Lane)
      return resolverInvalid();
    if (!Lane->Value && !JoinedGuard)
      return Value;
    ResolverConstraintKind Kind = ResolverConstraintKind::None;
    switch (Predicate->Opcode) {
    case NdOp::INT_EQUAL:
      Kind = Taken ? ResolverConstraintKind::Equal
                   : ResolverConstraintKind::NotEqual;
      break;
    case NdOp::INT_NOTEQUAL:
      Kind = Taken ? ResolverConstraintKind::NotEqual
                   : ResolverConstraintKind::Equal;
      break;
    case NdOp::INT_LESS:
      Kind = ConstantOnLeft
                 ? (Taken ? ResolverConstraintKind::UnsignedGreaterThan
                          : ResolverConstraintKind::UnsignedLessOrEqual)
                 : (Taken ? ResolverConstraintKind::UnsignedLessThan
                          : ResolverConstraintKind::UnsignedGreaterOrEqual);
      break;
    case NdOp::INT_LESSEQUAL:
      Kind = ConstantOnLeft
                 ? (Taken ? ResolverConstraintKind::UnsignedGreaterOrEqual
                          : ResolverConstraintKind::UnsignedLessThan)
                 : (Taken ? ResolverConstraintKind::UnsignedLessOrEqual
                          : ResolverConstraintKind::UnsignedGreaterThan);
      break;
    default:
      return Value;
    }
    // An upper bound of a value also bounds its low bytes where it fits them.
    if (!Lane->Value &&
        (Kind == ResolverConstraintKind::Equal ||
         Kind == ResolverConstraintKind::UnsignedLessThan ||
         Kind == ResolverConstraintKind::UnsignedLessOrEqual) &&
        Constant->Constant <= resolverWidthMask(Value.Value->Size) &&
        carriesLowBytes(Compared, Value.Value))
      Lane->Value = Value.Value;
    if (!Lane->Value)
      return Value;
    return constrainedLane(budgetedResolverConstraint(Lane->Value,
                                                      Constant->Constant, Kind,
                                                      consumeEvidence),
                           *Lane, Value.Value->Size);
  };

  auto constrainOnCondition = [&](ResolverResult Value,
                                  ResolverResult Condition, bool Taken) {
    return constrainPredicate(std::move(Value), std::move(Condition), Taken, 0);
  };

  // Control left a resolved jump for this successor, so the index the jump
  // dispatched on was the number of an entry that names the successor. Look
  // for the carried value in what the index was computed from.
  auto constrainOnTableEdge = [&](ResolverResult Value, int Pred, int Successor,
                                  unsigned Depth) -> ResolverResult {
    const std::vector<JumpTableEdgeFact> &Facts = ActiveValueQuery->TableEdges;
    const va_t Branch = Graph.Blocks[Pred].LastInsn->Addr;
    const va_t Target = Graph.Blocks[Successor].Start;
    if (!consumeEvidence(orderedSetLookupWork(Facts.size())))
      return resolverInvalid();
    const auto Fact = std::lower_bound(
        Facts.begin(), Facts.end(), Branch,
        [](const JumpTableEdgeFact &F, va_t Addr) { return F.Branch < Addr; });
    if (Fact == Facts.end() || Fact->Branch != Branch)
      return Value;
    if (!consumeEvidence(orderedSetLookupWork(Fact->Entries.size())))
      return resolverInvalid();
    llvm::SmallVector<std::pair<uint64_t, uint64_t>, 4> Runs;
    for (auto Entry =
             std::lower_bound(Fact->Entries.begin(), Fact->Entries.end(),
                              std::pair(Target, uint32_t{0}));
         Entry != Fact->Entries.end() && Entry->first == Target; ++Entry) {
      if (!consumeEvidence())
        return resolverInvalid();
      if (!Runs.empty() && Runs.back().second + 1 == Entry->second)
        Runs.back().second = Entry->second;
      else
        Runs.emplace_back(Entry->second, Entry->second);
    }
    if (Runs.empty())
      return Value;
    if (Runs.size() > limits::kMaxJumpTableEdgeRuns) {
      Runs.front().second = Runs.back().second;
      Runs.truncate(1);
    }
    if (!consumeProofPointLookup())
      return resolverInvalid();
    // The index is the one of this very jump only within the jump's block.
    const auto Point = Graph.findPoint({Fact->Index.Addr, Fact->Index.Seq});
    if (!Point || Point->first != Pred)
      return Value;
    const ResolverResult Index =
        resolvePredicate(Pred, Point->second, Fact->Index.Value, Depth + 1);
    if (Index.Kind != ResolverResultKind::Value)
      return Value;
    for (ResolverValue Named = Index.Value; Named; ++Depth) {
      if (Depth > MaxResolverDepth || !consumeEvidence()) {
        QueryResolverAnalysisIncomplete = true;
        QueryResolverDepthExceeded |= Depth > MaxResolverDepth;
        return resolverInvalid();
      }
      const uint64_t Mask = resolverWidthMask(Named->Size);
      if (Runs.back().second > Mask)
        return Value;
      std::optional<EdgeLane> Lane =
          namedEdgeLane(Named, Value.Value, /*MatchLowBytes=*/true);
      if (!Lane)
        return resolverInvalid();
      if (!Lane->Value &&
          Runs.back().second <= resolverWidthMask(Value.Value->Size) &&
          carriesLowBytes(Named, Value.Value))
        Lane->Value = Value.Value;
      if (Lane->Value) {
        std::vector<ResolverValue> Arms;
        for (const auto &[First, Last] : Runs) {
          ResolverValue Arm = Lane->Value;
          if (First == Last) {
            Arm = budgetedResolverConstraint(
                Arm, First, ResolverConstraintKind::Equal, consumeEvidence);
          } else {
            if (First != 0)
              Arm = budgetedResolverConstraint(
                  Arm, First, ResolverConstraintKind::UnsignedGreaterOrEqual,
                  consumeEvidence);
            Arm = budgetedResolverConstraint(
                Arm, Last, ResolverConstraintKind::UnsignedLessOrEqual,
                consumeEvidence);
          }
          if (!Arm)
            return resolverInvalid();
          Arms.push_back(std::move(Arm));
        }
        // Several runs are alternatives of one path, not a predecessor choice.
        return constrainedLane(Arms.size() == 1
                                   ? Arms.front()
                                   : budgetedResolverMerge(Lane->Value->Size,
                                                           "", std::move(Arms),
                                                           consumeEvidence),
                               *Lane, Value.Value->Size);
      }
      // The low bytes of an extended value are the value it extends.
      if (Named->K == ResolverValueExpr::Kind::ZeroExtend ||
          Named->K == ResolverValueExpr::Kind::SignExtend) {
        Named = Named->Input;
        continue;
      }
      // The compiler counts entries from the lowest case.
      if (Named->K != ResolverValueExpr::Kind::Transform || !Named->HasOpcode ||
          Named->Inputs.size() != 2 ||
          (Named->Opcode != NdOp::INT_ADD && Named->Opcode != NdOp::INT_SUB))
        return Value;
      const bool Added = Named->Opcode == NdOp::INT_ADD;
      const bool Swapped =
          Added && Named->Inputs[0] &&
          Named->Inputs[0]->K == ResolverValueExpr::Kind::Constant;
      const ResolverValue Number = Named->Inputs[Swapped ? 0 : 1];
      const ResolverValue Counted = Named->Inputs[Swapped ? 1 : 0];
      if (!Number || !Counted ||
          Number->K != ResolverValueExpr::Kind::Constant ||
          isAddressProvenance(Number->Provenance) ||
          Number->Size != Named->Size || Counted->Size != Named->Size)
        return Value;
      const uint64_t Offset = Added ? 0 - Number->Constant : Number->Constant;
      const uint64_t Span = Runs.back().second - Runs.front().first;
      for (auto &[First, Last] : Runs) {
        First = (First + Offset) & Mask;
        Last = (Last + Offset) & Mask;
      }
      if (Runs.back().second < Runs.front().first ||
          Runs.back().second - Runs.front().first != Span)
        return Value;
      Named = Counted;
    }
    return Value;
  };

  // Register transport, reaching frame stores and equivalent reloads share
  // the condition under which each predecessor's value reaches the use.
  auto constrainOnEdge = [&](ResolverResult Value, int Pred, int Successor,
                             unsigned Depth) -> ResolverResult {
    const ResolverFlowBlock &PredBlock = Graph.Blocks[Pred];
    if (ResolvingPredicate || Value.Kind != ResolverResultKind::Value ||
        !Value.Value || !PredBlock.LastInsn)
      return Value;
    if (!consumeEvidence(PredBlock.LastInsn->Ops.size()))
      return resolverInvalid();
    const auto Edges = resolverConditionEdges(*PredBlock.LastInsn);
    if (!Edges)
      return ActiveValueQuery && !ActiveValueQuery->TableEdges.empty()
                 ? constrainOnTableEdge(std::move(Value), Pred, Successor,
                                        Depth)
                 : Value;
    const bool IsTaken = Graph.Blocks[Successor].Start == Edges->TrueTarget;
    const bool IsFalse = Graph.Blocks[Successor].Start == Edges->FalseTarget;
    if (IsTaken == IsFalse)
      return Value;
    if (!consumeProofPointLookup())
      return resolverInvalid();
    const LowOp &Branch = *Edges->Condition;
    const auto Mode = predicateMode(ActiveValueQuery);
    if (Mode == ResolverPredicateMode::Unconstrained)
      return Value;
    // A loop can reach the same branch through many different lanes and
    // activations. Only reuse the local shape check, not its operands. Keep
    // the cold path on a short budget and never publish a partial scan.
    auto &Demand = PredBlock.PredicateDemand;
    int Before = -1;
    if (GraphWorkBudget && Demand.Registers == &TRI && Demand.Mode == Mode &&
        Demand.Work <= *GraphWorkBudget) {
      consumeEvidence(Demand.Work);
      Before = Demand.Before;
    } else {
      const size_t Start = GraphWorkBudget ? *GraphWorkBudget : 0;
      const auto Point = Graph.findPoint({Branch.Addr, Branch.Seq});
      if (Point && Point->first == Pred &&
          !predicateCannotFilter(Pred, Point->second, Branch.Inputs[1], Mode))
        Before = Point->second;
      if (GraphWorkBudget && !EvidenceBudgetExhausted)
        Demand = {&TRI, Start - *GraphWorkBudget, Before, Mode};
    }
    if (Before < 0)
      return Value;
    ResolverResult Condition =
        resolvePredicate(Pred, Before, Branch.Inputs[1], Depth + 1);
    return constrainOnCondition(std::move(Value), std::move(Condition),
                                IsTaken);
  };

  auto supportsLiteral = [&](uint16_t Size) {
    return CurrentImg->isELF() &&
           ((CurrentImg->Arch == Arch::ARM && Size == 4) ||
            (mips::hasClassicProcedureMode(*CurrentImg) &&
             CurrentImg->numbersAreAddresses() && CurrentImg->MIPS->PICGP &&
             Size == CurrentImg->getPointerSize()));
  };
  auto literalValue = [&](va_t Slot, uint16_t Size) -> ResolverValue {
    if (isMIPS(CurrentImg->Arch)) {
      const auto Page =
          readImmutableMIPSGOTPage(*CurrentImg, Slot, GraphWorkBudget);
      return Page ? budgetedResolverConstant(*Page, Size,
                                             ConstantAddressProvenance::Address,
                                             InvalidVA, consumeEvidence)
                  : ResolverValue();
    }
    // ARM ELF materializes a data/code address as
    //   ldr rN, [pc, #literal]
    //   add rN, pc, rN
    // where the literal carries R_ARM_REL32.  The loaded word is not itself a
    // pointer; it is a relocation-authenticated fragment whose owner is the
    // relocation symbol.  Preserve that owner so the exact ADD below can
    // complete the address without treating an arbitrary integer literal as
    // relocation evidence.  A word no relocation writes is the number it holds.
    if (!supportsLiteral(Size))
      return {};
    if (!consumeEvidence(CurrentImg->Segments.size()))
      return {};
    const Segment *SlotSegment = CurrentImg->getSegmentFor(Slot);
    if (!SlotSegment || !SlotSegment->isReadable() || SlotSegment->isWritable())
      return {};
    // The relocation list is read in order, one unit of evidence for each
    // entry, up to a second R_ARM_REL32 at Slot, which makes the literal
    // ambiguous.  The index finds the entries at Slot, and the charge is
    // what that read takes.
    const auto &Fields = armRel32Relocations();
    const auto [First, Last] = std::equal_range(
        Fields.begin(), Fields.end(), std::make_pair(Slot, size_t{0}),
        [](const std::pair<va_t, size_t> &L, const std::pair<va_t, size_t> &R) {
          return L.first < R.first;
        });
    const bool Ambiguous = Last - First > 1;
    if (!consumeEvidence(Ambiguous ? std::next(First)->second + 1
                                   : CurrentImg->Relocations.size()) ||
        Ambiguous)
      return {};
    if (First == Last) {
      const auto Number =
          readImmutableBranchScalar(*CurrentImg, Slot, Size, GraphWorkBudget);
      return Number
                 ? budgetedResolverConstant(*Number, Size,
                                            ConstantAddressProvenance::Scalar,
                                            InvalidVA, consumeEvidence)
                 : ResolverValue();
    }
    const RelocationEntry *Relocation = &CurrentImg->Relocations[First->second];
    if (Relocation->SymbolName.empty())
      return {};
    if (!consumeSymbolNameLookup(Relocation->SymbolName))
      return {};
    const Symbol *Target = CurrentImg->findSymbol(Relocation->SymbolName);
    if (!Target)
      return {};
    va_t Owner = InvalidVA;
    if (!consumeEvidenceSum(
            {CurrentImg->Segments.size(), CurrentImg->Sections.size()}))
      return {};
    if (const Section *TargetSection = CurrentImg->getSectionFor(Target->Addr))
      Owner = TargetSection->VA;
    else {
      if (!consumeEvidence(CurrentImg->Segments.size()))
        return {};
      if (const Segment *TargetSegment =
              CurrentImg->getSegmentFor(Target->Addr))
        Owner = TargetSegment->VA;
    }
    if (Owner == InvalidVA)
      return {};
    if (!consumeEvidence(CurrentImg->Segments.size()))
      return {};
    const uint8_t *Bytes = CurrentImg->readVA(Slot, Size);
    if (!Bytes)
      return {};
    uint32_t Encoded = 0;
    std::memcpy(&Encoded, Bytes, sizeof(Encoded));
    return budgetedResolverConstant(Encoded, Size,
                                    ConstantAddressProvenance::AddressFragment,
                                    Owner, consumeEvidence);
  };

  auto projectDefinition = [&](ResolverValue Full, const LaneView &Output,
                               const LaneView &Query,
                               bool ZeroExtendingWrite) -> ResolverResult {
    if (!Full || !sameContainer(Output, Query))
      return resolverInvalid();
    const uint32_t OBegin = Output.Begin;
    const uint32_t OEnd = OBegin + Output.Size;
    const uint32_t QBegin = Query.Begin;
    const uint32_t QEnd = QBegin + Query.Size;
    if (OBegin <= QBegin && QEnd <= OEnd) {
      // Decoders can carry a complete guest address in a wider temporary.
      // Selecting every guest pointer bit without changing the value retains
      // its address identity. A partial lane, nonzero discarded bits or a
      // scalar/fragment cannot acquire that authority from numeric equality.
      if (QBegin == OBegin && Query.Size &&
          Query.Size == CurrentImg->getPointerSize() &&
          Query.Size < sizeof(uint64_t) && Query.Size < Full->Size &&
          Full->K == ResolverValueExpr::Kind::Constant &&
          isExactAddressProvenance(Full->Provenance) &&
          (Full->Constant >> (Query.Size * 8u)) == 0)
        return resolverValue(budgetedResolverConstant(
            Full->Constant, Query.Size, Full->Provenance, Full->AddressOwnerVA,
            consumeEvidence));
      return resolverValue(
          resolverSlice(Full, static_cast<uint16_t>(QBegin - OBegin),
                        Query.Size, consumeEvidence, &EvidenceBudgetExhausted));
    }
    if (!ZeroExtendingWrite)
      return resolverInvalid();
    // A W/E-register write defines the full X/R register.  Bytes above the
    // narrow output become zero; a full-width read is the explicit zero-
    // extension of the written value.  Arbitrary cross-boundary subviews are
    // rejected rather than reconstructed heuristically.
    if (QBegin >= OEnd && QEnd <= Output.ContainerSize)
      return resolverValue(budgetedResolverZero(Query.Size, consumeEvidence));
    if (OBegin == 0 && QBegin == 0 && QEnd == Output.ContainerSize)
      return resolverValue(resolverExtend(
          Full, Query.Size, false, consumeEvidence, &EvidenceBudgetExhausted));
    return resolverInvalid();
  };

  // Canonicalize every frame address to an offset from the incoming stack
  // pointer.  A physical SP/FP register number is not a memory identity: push,
  // pop, dynamic adjustment, and FP setup create different epochs of that
  // register.  This point-sensitive affine dataflow proves equal epochs across
  // CFG joins and rejects any ambiguous or non-affine update.
  // These equations depend on the frozen graph and ABI, not on value-query
  // matching modes. Retain them when only those modes change; an incomplete
  // reconstruction still retires them before the next independent query.
  using FrameResultKind = detail::AffineFrameState::Kind;
  using FrameResult = detail::AffineFrameState::Result;
  detail::AffineFrameState FrameStates(consumeEvidence);
  auto frameInvalid = [] { return detail::AffineFrameState::invalid(); };
  auto frameValue = [](int64_t Offset) {
    return detail::AffineFrameState::constant(Offset);
  };
  using FrameKey = std::tuple<int, int, uint64_t>;
  // A loop revisits the same frame equations. Like value and memory walks,
  // index their stable nodes by block, retaining the complete key and charges.
  ResolverBlockMemo<FrameKey, FrameResult> FrameMemo;
  std::function<FrameResult(int, int, uint64_t, unsigned)> resolveFrameBase;
  std::function<FrameResult(int, int, const NdVar &, unsigned)> resolveFrameVar;

  auto adjustFrame = [&](FrameResult Base, const NdVar &Constant,
                         uint16_t ArithmeticSize, bool Subtract) {
    const auto Delta = stackSignedDelta(Constant, ArithmeticSize);
    return Delta ? FrameStates.adjust(Base, *Delta, Subtract) : frameInvalid();
  };
  // `and sp, -2^k` realigns the frame. Its result is a new anchor, not an
  // offset of its input: the distance is known only within the alignment.
  auto alignFrame = [&](int Block, int Before, const LowOp &Def,
                        unsigned Depth) {
    if (Def.NumInputs < 2 || !CurrentImg ||
        Def.Output.Size != CurrentImg->getPointerSize())
      return frameInvalid();
    for (unsigned MaskSide = 0; MaskSide < 2; ++MaskSide)
      if (const auto Alignment =
              stackAlignment(Def.Inputs[MaskSide], Def.Output.Size))
        return FrameStates.align(
            resolveFrameVar(Block, Before, Def.Inputs[1 - MaskSide], Depth + 1),
            *Alignment);
    return frameInvalid();
  };

  resolveFrameVar = [&](int Block, int Before, const NdVar &Value,
                        unsigned Depth) -> FrameResult {
    if (Block < 0 || Block >= static_cast<int>(Graph.Blocks.size()) ||
        Before < 0 || !CurrentImg ||
        Value.Size < CurrentImg->getPointerSize() ||
        ((!Value.isReg() && !Value.isTemp()) &&
         Value.Size != CurrentImg->getPointerSize()))
      return frameInvalid();
    if (!consumeEvidence())
      return frameInvalid();
    if (Value.isReg())
      return resolveFrameBase(Block, Before, Value.Offset, Depth);
    if (Depth > MaxResolverDepth) {
      markResolverDepthIncomplete();
      return frameInvalid();
    }
    if (!Value.isTemp())
      return frameInvalid();
    const std::vector<LowOp> &Ops = Graph.Blocks[Block].Ops;
    const int DefIndex = budgetedReachingDefIdx(
        Ops, std::min(Before, static_cast<int>(Ops.size())) - 1, Value);
    if (DefIndex < 0)
      return frameInvalid();
    const LowOp &Def = Ops[DefIndex];
    FrameResult Result = frameInvalid();
    if (Def.Opcode == NdOp::COPY && Def.NumInputs >= 1) {
      Result = resolveFrameVar(Block, DefIndex, Def.Inputs[0], Depth + 1);
    } else if (Def.Opcode == NdOp::INT_ZEXT && Def.NumInputs >= 1 &&
               CurrentImg &&
               Def.Inputs[0].Size == CurrentImg->getPointerSize() &&
               Def.Output.Size > Def.Inputs[0].Size) {
      Result = resolveFrameVar(Block, DefIndex, Def.Inputs[0], Depth + 1);
    } else if (Def.Opcode == NdOp::SUBBYTES && Def.NumInputs >= 2 &&
               CurrentImg && Def.Output.Size == CurrentImg->getPointerSize() &&
               Def.Inputs[0].Size > Def.Output.Size &&
               Def.Inputs[1].isConst() && Def.Inputs[1].Offset == 0) {
      const int WidenIndex =
          budgetedReachingDefIdx(Ops, DefIndex - 1, Def.Inputs[0]);
      if (WidenIndex >= 0) {
        const LowOp &Widen = Ops[WidenIndex];
        if (Widen.Opcode == NdOp::INT_ZEXT && Widen.NumInputs >= 1 &&
            Widen.Output == Def.Inputs[0] &&
            Widen.Inputs[0].Size == CurrentImg->getPointerSize() &&
            Widen.Output.Size > Widen.Inputs[0].Size)
          Result =
              resolveFrameVar(Block, WidenIndex, Widen.Inputs[0], Depth + 1);
      }
    } else if ((Def.Opcode == NdOp::INT_ADD || Def.Opcode == NdOp::INT_SUB) &&
               Def.NumInputs >= 2) {
      if (Def.Inputs[1].isConst())
        Result = adjustFrame(
            resolveFrameVar(Block, DefIndex, Def.Inputs[0], Depth + 1),
            Def.Inputs[1], Def.Output.Size, Def.Opcode == NdOp::INT_SUB);
      else if (Def.Opcode == NdOp::INT_ADD && Def.Inputs[0].isConst())
        Result = adjustFrame(
            resolveFrameVar(Block, DefIndex, Def.Inputs[1], Depth + 1),
            Def.Inputs[0], Def.Output.Size, false);
    } else if (Def.Opcode == NdOp::INT_AND) {
      Result = alignFrame(Block, DefIndex, Def, Depth);
    }
    const std::optional<bool> Guarded = instructionIsGuarded(Def.Addr);
    if (!Guarded)
      return frameInvalid();
    if (*Guarded)
      Result = FrameStates.merge(
          {resolveFrameVar(Block, DefIndex, Value, Depth + 1), Result});
    return Result;
  };

  // Numbers the stack and frame pointers of the entries other than the
  // function's own.
  const auto otherEntryPointer = [](int Block, bool IsFrame) {
    return static_cast<uint32_t>(Block) * 2 + (IsFrame ? 1 : 0);
  };
  resolveFrameBase = [&](int Block, int Before, uint64_t BaseReg,
                         unsigned Depth) -> FrameResult {
    if (Block < 0 || Block >= static_cast<int>(Graph.Blocks.size()) ||
        Before < 0)
      return frameInvalid();
    constexpr size_t FrameKeyWork = 3;
    FrameKey Key{Block, Before, BaseReg};
    if (!consumeMemoLookup(FrameKeyWork, FrameMemo.size()))
      return frameInvalid();
    auto MemoIt = FrameMemo.find(Key);
    if (MemoIt != FrameMemo.end())
      return MemoIt->second;
    if (Depth > MaxResolverDepth) {
      markResolverDepthIncomplete();
      return frameInvalid();
    }
    if (!consumeMemoInsert(FrameKeyWork, FrameMemo.size()))
      return frameInvalid();
    const FrameResult Reference = FrameStates.reference();
    if (Reference.K != FrameResultKind::Reference)
      return frameInvalid();
    // Publish the equation's identity before collecting dependencies. A
    // backedge reuses this node instead of expanding a context-local Cycle.
    MemoIt = FrameMemo.emplace(Key, Reference).first;

    const ResolverFlowBlock &B = Graph.Blocks[Block];
    const NdVar FrameRegister = NdVar::reg(
        BaseReg, static_cast<uint16_t>(CurrentImg->getPointerSize()));
    const LaneView Query = viewOf(FrameRegister);
    FrameResult Result = frameInvalid();
    bool Found = false;
    for (int I = std::min(Before, static_cast<int>(B.Ops.size())) - 1; I >= 0;
         --I) {
      const auto Previous =
          Graph.Definitions.previous(Block, B.Ops, I + 1, FrameRegister, Query,
                                     TRI, LaneViews, consumeEvidence);
      if (!Previous) {
        Found = true;
        break;
      }
      I = *Previous;
      if (I < 0)
        break;
      const LowOp &Def = B.Ops[I];
      if (Def.Opcode == NdOp::CALL || Def.Opcode == NdOp::INDIR_CALL) {
        if (const auto *Entry = physicalEntryAt(Def);
            Entry &&
            (BaseReg == TRI.FramePointer || BaseReg == TRI.StackPointer ||
             BaseReg == TRI.IntReturnReg)) {
          // The checked physical protocol establishes EBP from pre-call ESP;
          // its ESP and EAX are exact offsets from that same frame origin.
          const int64_t Offset =
              BaseReg == TRI.StackPointer   ? Entry->PostCallStackOffset
              : BaseReg == TRI.IntReturnReg ? Entry->RegistrationOffset
                                            : 0;
          Found = true;
          Result = FrameStates.adjust(
              resolveFrameBase(Block, I, TRI.StackPointer, Depth + 1), Offset,
              false);
          break;
        }
        if (BaseReg == TRI.StackPointer)
          if (const auto Pop = independentCallPop(Def)) {
            Found = true;
            Result = FrameStates.adjust(
                resolveFrameBase(Block, I, TRI.StackPointer, Depth + 1), *Pop,
                false);
            break;
          }
        const bool QueryPreserved = callPreservesLane(Def, Query);
        if (!QueryPreserved) {
          Found = true;
          Result = frameInvalid();
          break;
        }
      }
      const LaneView Output = viewOf(Def.Output);
      if (!sameContainer(Output, Query))
        continue;
      const uint32_t OBegin = Output.Begin;
      const uint32_t OEnd = OBegin + Output.Size;
      const uint32_t QBegin = Query.Begin;
      const uint32_t QEnd = QBegin + Query.Size;
      if (!(OBegin < QEnd && QBegin < OEnd))
        continue;
      Found = true;
      // A partial write to SP/FP cannot preserve an affine frame identity.
      if (OBegin > QBegin || OEnd < QEnd) {
        Result = frameInvalid();
        break;
      }
      if (Def.Opcode == NdOp::COPY && Def.NumInputs >= 1) {
        Result = resolveFrameVar(Block, I, Def.Inputs[0], Depth + 1);
      } else if (Def.Opcode == NdOp::INT_ZEXT && Def.NumInputs >= 1 &&
                 CurrentImg &&
                 Def.Inputs[0].Size == CurrentImg->getPointerSize() &&
                 Def.Output.Size > Def.Inputs[0].Size) {
        Result = resolveFrameVar(Block, I, Def.Inputs[0], Depth + 1);
      } else if (Def.Opcode == NdOp::SUBBYTES && Def.NumInputs >= 2 &&
                 CurrentImg &&
                 Def.Output.Size == CurrentImg->getPointerSize() &&
                 Def.Inputs[0].Size > Def.Output.Size &&
                 Def.Inputs[1].isConst() && Def.Inputs[1].Offset == 0) {
        const int WidenIndex =
            budgetedReachingDefIdx(B.Ops, I - 1, Def.Inputs[0]);
        if (WidenIndex >= 0) {
          const LowOp &Widen = B.Ops[WidenIndex];
          if (Widen.Opcode == NdOp::INT_ZEXT && Widen.NumInputs >= 1 &&
              Widen.Output == Def.Inputs[0] &&
              Widen.Inputs[0].Size == CurrentImg->getPointerSize() &&
              Widen.Output.Size > Widen.Inputs[0].Size)
            Result =
                resolveFrameVar(Block, WidenIndex, Widen.Inputs[0], Depth + 1);
        }
      } else if ((Def.Opcode == NdOp::INT_ADD || Def.Opcode == NdOp::INT_SUB) &&
                 Def.NumInputs >= 2) {
        if (Def.Inputs[1].isConst())
          Result = adjustFrame(
              resolveFrameVar(Block, I, Def.Inputs[0], Depth + 1),
              Def.Inputs[1], Def.Output.Size, Def.Opcode == NdOp::INT_SUB);
        else if (Def.Opcode == NdOp::INT_ADD && Def.Inputs[0].isConst())
          Result =
              adjustFrame(resolveFrameVar(Block, I, Def.Inputs[1], Depth + 1),
                          Def.Inputs[0], Def.Output.Size, false);
      } else if (Def.Opcode == NdOp::INT_AND) {
        Result = alignFrame(Block, I, Def, Depth);
      }
      const std::optional<bool> Guarded = instructionIsGuarded(Def.Addr);
      if (!Guarded) {
        FrameMemo.erase(MemoIt);
        return frameInvalid();
      }
      if (*Guarded) {
        // A predicated frame-register write is a merge of the old and new
        // epochs.  Unless both paths prove the same canonical offset, the
        // frame identity is ambiguous and must fail closed.
        Result = FrameStates.merge(
            {resolveFrameBase(Block, I, BaseReg, Depth + 1), Result});
      }
      break;
    }

    if (!Found) {
      std::vector<FrameResult> Incoming;
      if (B.Preds.size() == std::numeric_limits<size_t>::max()) {
        consumeEvidence(std::numeric_limits<size_t>::max());
        FrameMemo.erase(MemoIt);
        return frameInvalid();
      }
      const size_t IncomingCapacity = B.Preds.size() + 1;
      if (!consumeEvidenceProduct(IncomingCapacity, 2) || !consumeEvidence(2)) {
        FrameMemo.erase(MemoIt);
        return frameInvalid();
      }
      Incoming.reserve(IncomingCapacity);
      if (IsRootBlock[Block]) {
        if (!consumeEvidence()) {
          FrameMemo.erase(MemoIt);
          return frameInvalid();
        }
        // A disconnected/address-taken root has an independent incoming
        // frame state.  It cannot borrow the function entry's spill slots:
        // its own are apart from them at no known distance.  The runtime
        // enters a handler with its function's frame pointer.
        const bool IsStack = BaseReg == TRI.StackPointer;
        if (B.Start == CurrentFuncEntry)
          Incoming.push_back(IsStack ? frameValue(0) : frameInvalid());
        else if (IsStack || BaseReg == TRI.FramePointer)
          Incoming.push_back(FrameStates.otherEntry(
              otherEntryPointer(Block, /*IsFrame=*/!IsStack)));
        else
          Incoming.push_back(frameInvalid());
      }
      for (int Pred : B.Preds) {
        if (!consumeEvidence()) {
          Incoming.clear();
          break;
        }
        FrameResult PredResult = resolveFrameBase(
            Pred, static_cast<int>(Graph.Blocks[Pred].Ops.size()), BaseReg,
            Depth + 1);
        if (!consumeEvidence()) {
          Incoming.clear();
          break;
        }
        Incoming.push_back(std::move(PredResult));
      }
      Result = Incoming.empty() ? frameInvalid() : FrameStates.merge(Incoming);
    }

    return FrameStates.define(Reference, Result) ? Reference : frameInvalid();
  };

  // A realigned frame's cells are keyed by their anchor, a base no register
  // number can collide with.
  constexpr uint64_t RealignedFrameBase = uint64_t{1} << 63;
  auto frameBaseOf = [&](uint32_t Anchor) {
    return Anchor ? RealignedFrameBase | Anchor : TRI.StackPointer;
  };
  // Whether a base is the frame pointer another entry came with: its cells are
  // the function's, which the code that ran before knows by other coordinates.
  auto isIncomingFrame = [&](uint64_t Base) {
    if (!(Base & RealignedFrameBase))
      return false;
    const auto Pointer = FrameStates.otherEntryOf(
        static_cast<uint32_t>(Base & ~RealignedFrameBase));
    return Pointer && *Pointer % 2 != 0;
  };
  // Whether two frame cells may share a byte. Cells of one base compare
  // exactly; otherwise each lies within the incoming-SP bounds of its anchor.
  auto frameCellsMayOverlap = [&](uint64_t BaseA, int64_t OffsetA,
                                  uint64_t SizeA, uint64_t BaseB,
                                  int64_t OffsetB, uint64_t SizeB) {
    using Span = std::pair<int64_t, int64_t>;
    const auto span = [&](uint64_t Base, int64_t Offset,
                          uint64_t Size) -> std::optional<Span> {
      std::optional<Span> Bounds;
      if (Base == TRI.StackPointer)
        Bounds = Span{0, 0};
      else if ((Base & RealignedFrameBase) &&
               (Base & ~RealignedFrameBase) <=
                   std::numeric_limits<uint32_t>::max())
        Bounds = FrameStates.anchorBounds(
            static_cast<uint32_t>(Base & ~RealignedFrameBase));
      if (!Bounds ||
          Size > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        return std::nullopt;
      const auto Begin = stackCheckedOffset(Bounds->first, Offset, false);
      const auto High = stackCheckedOffset(Bounds->second, Offset, false);
      const auto End =
          High ? stackCheckedOffset(*High, static_cast<int64_t>(Size), false)
               : std::nullopt;
      if (!Begin || !End)
        return std::nullopt;
      return Span{*Begin, *End};
    };
    if (BaseA == BaseB) {
      const auto EndA =
          stackCheckedOffset(OffsetA,
                             static_cast<int64_t>(std::min<uint64_t>(
                                 SizeA, std::numeric_limits<int64_t>::max())),
                             false);
      const auto EndB =
          stackCheckedOffset(OffsetB,
                             static_cast<int64_t>(std::min<uint64_t>(
                                 SizeB, std::numeric_limits<int64_t>::max())),
                             false);
      return !EndA || !EndB || (OffsetA < *EndB && OffsetB < *EndA);
    }
    const auto A = span(BaseA, OffsetA, SizeA);
    const auto B = span(BaseB, OffsetB, SizeB);
    return !A || !B || (A->first < B->second && B->first < A->second);
  };

  auto canonicalFrameSlotKey = [&](int Block, int FromIdx, const NdVar &Address,
                                   uint64_t &BaseReg, int64_t &Offset) {
    if (Block < 0 || Block >= static_cast<int>(Graph.Blocks.size()))
      return false;
    // FromIdx names the last operation preceding this exact operand use.  The
    // shared frame resolver follows direct SP/FP values and derived GPR/TEMP
    // address expressions across CFG edges, while merging predicated writes
    // and stack-pointer epochs conservatively.
    NdVar GuestAddress = Address;
    if ((GuestAddress.isReg() || GuestAddress.isTemp()) && CurrentImg &&
        CurrentImg->getPointerSize() != 0 &&
        GuestAddress.Size > CurrentImg->getPointerSize())
      GuestAddress.Size = CurrentImg->getPointerSize();
    FrameResult AddressState =
        FrameStates.value(resolveFrameVar(Block, FromIdx + 1, GuestAddress,
                                          /*Depth=*/0));
    if (AddressState.K != FrameResultKind::Value)
      return false;
    BaseReg = frameBaseOf(AddressState.Anchor);
    Offset = AddressState.Offset;
    return true;
  };

  auto definitelyNonFrameAddress = [&](const std::vector<LowOp> &Ops,
                                       int Before, NdVar Address) {
    std::set<std::pair<VnodeSpace, uint64_t>> Seen;
    std::function<bool(NdVar, int, int)> Walk = [&](NdVar V, int From,
                                                    int Depth) -> bool {
      if (!consumeEvidence())
        return false;
      if (Depth >= limits::kMaxQuasiCopyDepth)
        return false;
      if (V.isConst())
        return isExactAddressProvenance(V.Provenance);
      if (V.isReg() && TRI.isFrameReg(V.Offset))
        return false;
      if (!V.isReg() && !V.isTemp())
        return false;
      constexpr size_t SeenKeyWork = 2;
      if (!consumeEvidenceProduct(SeenKeyWork,
                                  orderedSetLookupWork(Seen.size())) ||
          !consumeEvidenceSum({SeenKeyWork * 2, size_t{2}}))
        return false;
      if (!Seen.insert({V.Space, V.Offset}).second)
        return false;
      int D = budgetedReachingDefIdx(Ops, From, V);
      if (D < 0)
        return false;
      const LowOp &Def = Ops[D];
      switch (Def.Opcode) {
      case NdOp::COPY:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::SUBBYTES:
        return Def.NumInputs >= 1 && Walk(Def.Inputs[0], D - 1, Depth + 1);
      case NdOp::INT_ADD:
        if (Def.NumInputs < 2)
          return false;
        return (Walk(Def.Inputs[0], D - 1, Depth + 1) &&
                Def.Inputs[1].isConst() &&
                Def.Inputs[1].Provenance ==
                    ConstantAddressProvenance::Scalar) ||
               (Walk(Def.Inputs[1], D - 1, Depth + 1) &&
                Def.Inputs[0].isConst() &&
                Def.Inputs[0].Provenance == ConstantAddressProvenance::Scalar);
      case NdOp::INT_SUB:
        return Def.NumInputs >= 2 && Walk(Def.Inputs[0], D - 1, Depth + 1) &&
               Def.Inputs[1].isConst() &&
               Def.Inputs[1].Provenance == ConstantAddressProvenance::Scalar;
      case NdOp::SELECT:
        return Def.NumInputs >= 3 && Walk(Def.Inputs[1], D - 1, Depth + 1) &&
               Walk(Def.Inputs[2], D - 1, Depth + 1);
      default:
        return false;
      }
    };
    return Walk(Address, Before, 0);
  };

  // An alternative can overwrite the stored value or the address arithmetic
  // without changing the CFG. Check the immutable slice once, only if a
  // private AArch64 spill needs additional address evidence.
  std::optional<bool> FixedFrameCode;
  auto fixedFrameCode = [&] {
    if (FixedFrameCode)
      return *FixedFrameCode;
    if (CurrentImg->Arch != Arch::AArch64 || Insns.empty() ||
        Insns.rbegin()->first > InvalidVA - 4)
      return false;
    const va_t First = Insns.begin()->first, End = Insns.rbegin()->first + 4;
    const auto *Kernel = CurrentImg->AArch64LinuxKernel.get();
    if (!consumeEvidence(CurrentImg->BytePatchRanges.size() * 2))
      return false;
    if (Kernel && Kernel->AlternativeSites.empty() &&
        !consumeEvidence(Kernel->TableSize / 4))
      return false;
    FixedFrameCode =
        Kernel ? !Kernel->mayPatchInstructions(*CurrentImg, First, End)
               : !CurrentImg->hasBytePatchIn(First, End - First);
    return *FixedFrameCode;
  };

  // A frame store through a bounded index (`ring[i & 15] = v`) writes only
  // within [frame + c, frame + c + max + size).  An index is bounded when every
  // definition reaching the store bounds it: an AND with a constant mask or a
  // zero extension from at most two bytes, optionally scaled by a small
  // constant. An indexed AArch64 store can also select between bounded
  // values. A live-in, partial or predicated write, or an unproved call
  // clobber leaves the index unbounded.
  struct FrameStoreRange {
    uint64_t Base;
    int64_t Begin;
    int64_t End;
  };
  using Occurrence = std::pair<int, int>;
  using Occurrences = llvm::SmallVector<Occurrence, 4>;
  // Collects the definitions of V that reach the point after Ops[From] of
  // Blk.  A block entered again adds nothing: its other entries supply the
  // value that flows around the cycle.
  // Membership is queried, never iterated. Keep the existing logical
  // lookup charge and predecessor order while avoiding per-node allocation.
  using VisitedBlocks = llvm::SmallDenseSet<int, 8>;
  auto reachingDefs = [&](const auto &Self, int Blk, int From, const NdVar &V,
                          VisitedBlocks &Visited, Occurrences &Defs,
                          bool Private) -> bool {
    const std::vector<LowOp> &Ops = Graph.Blocks[Blk].Ops;
    for (int I = std::min(From, static_cast<int>(Ops.size()) - 1); I >= 0;
         --I) {
      if (!consumeEvidence())
        return false;
      const LowOp &Op = Ops[I];
      // A call or an intrinsic may write the register without naming it as
      // its output.  A check that only faults writes none (the alignment
      // check of the `movaps` that clears the ring before its first store).
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          (!Private || !callPreservesLane(Op, viewOf(V))))
        return false;
      // The private AArch64 walk also admits validated memory/value
      // intrinsics. Their complete register outputs are checked below.
      if (Op.Opcode == NdOp::INTRINSIC && !intrinsicOnlyChecksForAFault(Op) &&
          (!Private || (!lowAArch64AddressMemoryShapeIsValid(Op) &&
                        !lowIntrinsicHasOnlyValueEffects(Op))))
        return false;
      const NdVar &Out = Op.Output;
      if (Out.Space != V.Space || Out.Size == 0 ||
          Out.Offset >= V.Offset + V.Size || V.Offset >= Out.Offset + Out.Size)
        continue;
      const std::optional<bool> Guarded = instructionIsGuarded(Op.Addr);
      if (Out.Offset != V.Offset || Out.Size != V.Size || !Guarded ||
          *Guarded || Defs.size() >= 16)
        return false;
      Defs.emplace_back(Blk, I);
      return true;
    }
    if (IsRootBlock[Blk] || Graph.Blocks[Blk].Preds.empty() ||
        !consumeEvidence(orderedSetLookupWork(Visited.size()) + 2))
      return false;
    if (!Visited.insert(Blk).second)
      return true;
    for (int Pred : Graph.Blocks[Blk].Preds)
      if (Pred < 0 || Pred >= static_cast<int>(Graph.Blocks.size()) ||
          !Self(Self, Pred, static_cast<int>(Graph.Blocks[Pred].Ops.size()) - 1,
                V, Visited, Defs, Private))
        return false;
    return true;
  };
  auto boundedFrameStoreRange =
      [&](int Block, int Before, const NdVar &Address, uint16_t StoreSize,
          const LowOp *Indexed = nullptr) -> std::optional<FrameStoreRange> {
    if (Block < 0 || Block >= static_cast<int>(Graph.Blocks.size()) ||
        StoreSize == 0)
      return std::nullopt;
    auto numeric = [](const NdVar &V) -> std::optional<int64_t> {
      if (!V.isConst() || V.Size == 0 || V.Size > 8 ||
          isAddressProvenance(V.Provenance))
        return std::nullopt;
      return V.Size == 8 ? static_cast<int64_t>(V.Offset)
                         : llvm::SignExtend64(V.Offset, V.Size * 8);
    };
    std::function<std::optional<uint64_t>(const NdVar &, int, int, unsigned)>
        indexMax = [&](const NdVar &V, int Blk, int From,
                       unsigned Depth) -> std::optional<uint64_t> {
      if (Indexed && V.isConst()) {
        const auto N = numeric(V);
        if (N && *N >= 0)
          return static_cast<uint64_t>(*N);
        return std::nullopt;
      }
      if (Depth >= limits::kMaxQuasiCopyDepth || (!V.isReg() && !V.isTemp()))
        return std::nullopt;
      VisitedBlocks Visited;
      Occurrences Defs;
      if (!reachingDefs(reachingDefs, Blk, From, V, Visited, Defs,
                        Indexed != nullptr) ||
          Defs.empty())
        return std::nullopt;
      uint64_t Bound = 0;
      for (const auto &[DefBlock, DefIdx] : Defs) {
        const LowOp &Def = Graph.Blocks[DefBlock].Ops[DefIdx];
        std::optional<uint64_t> Max;
        if (Def.NumInputs >= 1) {
          switch (Def.Opcode) {
          case NdOp::SELECT:
            if (Indexed && Def.NumInputs == 3 && Def.Inputs[1].Size == V.Size &&
                Def.Inputs[2].Size == V.Size) {
              const auto L =
                  indexMax(Def.Inputs[1], DefBlock, DefIdx - 1, Depth + 1);
              if (!L)
                break;
              const auto R =
                  indexMax(Def.Inputs[2], DefBlock, DefIdx - 1, Depth + 1);
              if (R)
                Max = std::max(*L, *R);
            }
            break;
          case NdOp::COPY:
            if (Def.Inputs[0].Size == V.Size)
              Max = indexMax(Def.Inputs[0], DefBlock, DefIdx - 1, Depth + 1);
            break;
          case NdOp::INT_ZEXT:
            if (Def.Inputs[0].Size != 0 && Def.Inputs[0].Size <= 2)
              Max = (uint64_t{1} << (Def.Inputs[0].Size * 8)) - 1;
            else if (Def.Inputs[0].Size != 0)
              Max = indexMax(Def.Inputs[0], DefBlock, DefIdx - 1, Depth + 1);
            break;
          case NdOp::INT_AND:
            for (unsigned K = 0; K < 2 && K < Def.NumInputs && !Max; ++K)
              if (const auto Mask = numeric(Def.Inputs[K]);
                  Mask && *Mask >= 0 &&
                  static_cast<uint64_t>(*Mask) <
                      ::neverd::limits::ir::kJumpTableResolverSliceMaxIndexSpan)
                Max = static_cast<uint64_t>(*Mask);
            break;
          case NdOp::INT_MULT:
            for (unsigned K = 0; K < 2 && K < Def.NumInputs && !Max; ++K)
              if (const auto Scale = numeric(Def.Inputs[K]);
                  Scale && *Scale > 0 && *Scale <= 16)
                if (const auto Factor = indexMax(Def.Inputs[1 - K], DefBlock,
                                                 DefIdx - 1, Depth + 1);
                    Factor && *Factor < ::neverd::limits::ir::
                                            kJumpTableResolverSliceMaxIndexSpan)
                  Max = *Factor * static_cast<uint64_t>(*Scale);
            break;
          default:
            break;
          }
        }
        if (!Max)
          return std::nullopt;
        Bound = std::max(Bound, *Max);
      }
      return Bound;
    };
    if (Indexed) {
      // The validated register-offset STR scales the full X index. Bound
      // it before scaling, and include the complete final write in the span.
      const auto Store = aarch64AddressMemoryInstruction(
          Indexed->Inputs[kAddressMemoryWordOperand + 1].Offset);
      uint64_t Base;
      int64_t Offset;
      if (!Store->usesFullWidthIndex() || !fixedFrameCode() ||
          !canonicalFrameSlotKey(Block, Before, Address, Base, Offset))
        return std::nullopt;
      const auto Max = indexMax(Indexed->Inputs[kAddressMemoryIndexOperand + 1],
                                Block, Before, 0);
      if (!Max ||
          *Max > (::neverd::limits::ir::kJumpTableResolverSliceMaxIndexSpan >>
                  Store->indexShift()))
        return std::nullopt;
      auto End = stackCheckedOffset(
          Offset, (*Max << Store->indexShift()) + StoreSize, false);
      if (End)
        return FrameStoreRange{Base, Offset, *End};
      return std::nullopt;
    }
    // The address itself is formed by the store's own instruction.
    const std::vector<LowOp> &Ops = Graph.Blocks[Block].Ops;
    auto localDef = [&](int From, const NdVar &V) {
      VisitedBlocks Visited;
      Occurrences Defs;
      Visited.insert(Block);
      if (!reachingDefs(reachingDefs, Block, From, V, Visited, Defs, false) ||
          Defs.size() != 1 || Defs.front().first != Block)
        return -1;
      return Defs.front().second;
    };
    struct Terms {
      bool Frame = false;
      int64_t Offset = 0;
      uint64_t Span = 0;
      uint64_t Base = InvalidVA;
    };
    std::function<std::optional<Terms>(const NdVar &, int, unsigned)> split =
        [&](const NdVar &V, int From, unsigned Depth) -> std::optional<Terms> {
      if (Depth >= limits::kMaxQuasiCopyDepth)
        return std::nullopt;
      if (const auto Constant = numeric(V))
        return Terms{false, *Constant, 0};
      if (!V.isReg() && !V.isTemp())
        return std::nullopt;
      uint64_t FrameBase = InvalidVA;
      int64_t FrameOffset = 0;
      if (canonicalFrameSlotKey(Block, From, V, FrameBase, FrameOffset))
        return Terms{true, FrameOffset, 0, FrameBase};
      if (const int D = localDef(From, V); D >= 0) {
        const LowOp &Def = Ops[D];
        // COPY and the 32-to-64-bit address zero extension transport the
        // address; a narrower zero extension is an index term below.
        if ((Def.Opcode == NdOp::COPY ||
             (Def.Opcode == NdOp::INT_ZEXT && Def.NumInputs >= 1 &&
              Def.Inputs[0].Size >= 4)) &&
            Def.NumInputs >= 1)
          return split(Def.Inputs[0], D - 1, Depth + 1);
        if (Def.Opcode == NdOp::INT_ADD && Def.NumInputs >= 2) {
          const auto Left = split(Def.Inputs[0], D - 1, Depth + 1);
          const auto Right =
              Left ? split(Def.Inputs[1], D - 1, Depth + 1) : std::nullopt;
          if (!Left || !Right || (Left->Frame && Right->Frame) ||
              Left->Span + Right->Span >
                  ::neverd::limits::ir::kJumpTableResolverSliceMaxIndexSpan)
            return std::nullopt;
          return Terms{Left->Frame || Right->Frame,
                       Left->Offset + Right->Offset, Left->Span + Right->Span,
                       Left->Frame ? Left->Base : Right->Base};
        }
      }
      if (const auto Max = indexMax(V, Block, From, Depth + 1))
        return Terms{false, 0, *Max, InvalidVA};
      return std::nullopt;
    };
    const auto Store = split(Address, Before, 0);
    if (!Store || !Store->Frame ||
        Store->Span > ::neverd::limits::ir::kJumpTableResolverSliceMaxIndexSpan)
      return std::nullopt;
    return FrameStoreRange{Store->Base, Store->Offset,
                           Store->Offset + static_cast<int64_t>(Store->Span) +
                               static_cast<int64_t>(StoreSize)};
  };

  // Calls obey the platform ABI: without a current-frame-derived argument,
  // stored pointer, or returned pointer, an ordinary callee cannot name a
  // private caller-frame cell.  Track that narrow provenance fact directly in
  // the immutable resolver graph.  This is a may-taint walk rather than an
  // equality proof so SELECT/arithmetic/subregister reshapes cannot hide an
  // escaping frame address.  LOAD and CALL results start new values; a frame
  // pointer first written to memory is caught at that STORE before any later
  // reload could obscure its origin.
  std::function<std::optional<bool>(int, int, const NdVar &, unsigned)>
      walkFrameTaint;
  walkFrameTaint = [&](int Block, int Before, const NdVar &Value,
                       unsigned Depth) -> std::optional<bool> {
    if (PrivateFrameTaintWork == 0) {
      QueryResolverAnalysisIncomplete = true;
      return std::nullopt;
    }
    --PrivateFrameTaintWork;
    if (Value.isConst() || Value.Size == 0)
      return false;
    if (!Value.isReg() && !Value.isTemp())
      return false;
    if (Block < 0 || Block >= static_cast<int>(Graph.Blocks.size()) ||
        Before < 0) {
      QueryResolverAnalysisIncomplete = true;
      return std::nullopt;
    }
    if (Value.isReg() && TRI.isFrameReg(Value.Offset)) {
      const bool WasIncomplete = QueryResolverAnalysisIncomplete;
      const FrameResult Frame = FrameStates.value(
          resolveFrameBase(Block, Before, Value.Offset, Depth + 1));
      if (!WasIncomplete && QueryResolverAnalysisIncomplete)
        return std::nullopt;
      if (Frame.K == FrameResultKind::Value)
        return true;
      // An incoming caller FP or another non-affine scalar is not thereby a
      // current-frame address.  The stack pointer always addresses this
      // activation's stack, though: after a dynamic adjustment it still names
      // current-frame cells.  An actual resolver resource/depth failure was
      // handled above.
      return Value.Offset == TRI.StackPointer;
    }
    if (Depth > MaxResolverDepth) {
      markResolverDepthIncomplete();
      return std::nullopt;
    }

    LaneKey Key{Block, Before, static_cast<uint8_t>(Value.Space), Value.Offset,
                Value.Size};
    if (!consumeMemoLookup(LaneKeyWork, FrameAddressTaintMemo.size()))
      return std::nullopt;
    auto MemoIt = FrameAddressTaintMemo.find(Key);
    if (MemoIt != FrameAddressTaintMemo.end()) {
      // A recursive exact state with no discovered frame seed contributes no
      // new taint, but it leaves every enclosing false provisional.
      if (!MemoIt->second)
        ++FrameAddressTaintPendingHits;
      return MemoIt->second.value_or(false);
    }
    if (!consumeMemoInsert(LaneKeyWork, FrameAddressTaintMemo.size()))
      return std::nullopt;
    MemoIt = FrameAddressTaintMemo.try_emplace(Key, std::nullopt).first;
    const size_t PendingHitsAtEntry = FrameAddressTaintPendingHits;
    // A provisional false can be shared inside this search only.
    auto finish = [&](bool Tainted) {
      if (Tainted || FrameAddressTaintPendingHits == PendingHitsAtEntry)
        MemoIt->second = Tainted;
      else
        PendingFrameLanes.push_back(MemoIt);
      return Tainted;
    };

    const ResolverFlowBlock &B = Graph.Blocks[Block];
    const LaneView Query = viewOf(Value);
    if (!Query.Valid) {
      FrameAddressTaintMemo.erase(MemoIt);
      QueryResolverAnalysisIncomplete = true;
      return std::nullopt;
    }
    for (int I = std::min(Before, static_cast<int>(B.Ops.size())) - 1; I >= 0;
         --I) {
      if (!consumeEvidence()) {
        FrameAddressTaintMemo.erase(MemoIt);
        return std::nullopt;
      }
      const LowOp &Def = B.Ops[I];
      if ((Def.Opcode == NdOp::CALL || Def.Opcode == NdOp::INDIR_CALL) &&
          Value.isReg()) {
        const bool Preserved = callPreservesLane(Def, Query);
        if (EvidenceBudgetExhausted) {
          FrameAddressTaintMemo.erase(MemoIt);
          return std::nullopt;
        }
        if (!Preserved) {
          MemoIt->second = false;
          return false;
        }
      }

      const LaneView Output = viewOf(Def.Output);
      if (!sameContainer(Output, Query))
        continue;
      const uint32_t OEnd = Output.Begin + Output.Size;
      const uint32_t QEnd = Query.Begin + Query.Size;
      if (!(Output.Begin < QEnd && Query.Begin < OEnd))
        continue;

      const bool PartialOverwrite = Output.Begin > Query.Begin || OEnd < QEnd;
      // The original indexed LDR and a scalar LOAD read the same kind of
      // fresh value; a frame-derived stored pointer is checked at publication.
      const bool FreshValue =
          (lowAArch64AddressLoadShapeIsValid(Def) && fixedFrameCode()) ||
          Def.Opcode == NdOp::LOAD || Def.Opcode == NdOp::CALL ||
          Def.Opcode == NdOp::INDIR_CALL || Def.Opcode == NdOp::ATOMIC_XCHG ||
          Def.Opcode == NdOp::ATOMIC_ADD || Def.Opcode == NdOp::ATOMIC_CMPXCHG;
      bool Tainted = false;
      if (!FreshValue) {
        // Address bits of a PAC/AUT result are the pointer operand.  The
        // modifier, key, and mode only sign that pointer, so an SP modifier
        // does not publish a frame cell.  A pointer operand that is SP still
        // taints through the ordinary frame-register check.
        const bool SignedPointer =
            Def.Opcode == NdOp::INTRINSIC && lowAArch64PAuthShapeIsValid(Def);
        const int InputBegin = SignedPointer ? 1 : 0;
        const int InputEnd = SignedPointer ? 2 : Def.NumInputs;
        for (int Input = InputBegin; Input < InputEnd; ++Input) {
          if (!consumeEvidence()) {
            FrameAddressTaintMemo.erase(MemoIt);
            return std::nullopt;
          }
          const std::optional<bool> InputTaint =
              walkFrameTaint(Block, I, Def.Inputs[Input], Depth + 1);
          if (!InputTaint) {
            FrameAddressTaintMemo.erase(MemoIt);
            return std::nullopt;
          }
          Tainted |= *InputTaint;
        }
      }
      const std::optional<bool> Guarded = instructionIsGuarded(Def.Addr);
      if (!Guarded) {
        FrameAddressTaintMemo.erase(MemoIt);
        return std::nullopt;
      }
      // A partial lane write leaves the untouched bytes of the queried
      // pointer live even when the instruction is unconditional.  Merge that
      // prior value just as a predicated full-width definition does; otherwise
      // a byte/halfword clobber could hide an escaped frame address.
      if (*Guarded || PartialOverwrite) {
        const std::optional<bool> Old =
            walkFrameTaint(Block, I, Value, Depth + 1);
        if (!Old) {
          FrameAddressTaintMemo.erase(MemoIt);
          return std::nullopt;
        }
        Tainted |= *Old;
      }
      return finish(Tainted);
    }

    bool Tainted = false;
    for (int Pred : B.Preds) {
      if (!consumeEvidence()) {
        FrameAddressTaintMemo.erase(MemoIt);
        return std::nullopt;
      }
      if (Pred < 0 || Pred >= static_cast<int>(Graph.Blocks.size())) {
        FrameAddressTaintMemo.erase(MemoIt);
        QueryResolverAnalysisIncomplete = true;
        return std::nullopt;
      }
      const std::optional<bool> Incoming =
          walkFrameTaint(Pred, static_cast<int>(Graph.Blocks[Pred].Ops.size()),
                         Value, Depth + 1);
      if (!Incoming) {
        FrameAddressTaintMemo.erase(MemoIt);
        return std::nullopt;
      }
      Tainted |= *Incoming;
    }
    return finish(Tainted);
  };

  // This is an OR over all reaching definitions. A cycle that has not
  // reached a seed need not be traversed again on another predecessor in
  // the same search. Only a complete, seed-free search settles every such
  // lane as false; a hit on any other path or an incomplete search discards
  // the provisional answers before the next independent query.
  auto mayDependOnCurrentFrameAddress = [&](int Block, int Before,
                                            const NdVar &Value) {
    const auto Tainted = walkFrameTaint(Block, Before, Value, 0);
    for (auto Pending : PendingFrameLanes) {
      if (!Tainted || *Tainted)
        FrameAddressTaintMemo.erase(Pending);
      else
        Pending->second = false;
    }
    PendingFrameLanes.clear();
    return Tainted;
  };

  // A merged pointer may select an external destination on one edge
  // and a local scratch cell on another. With the private-slot audit
  // already established, every definition must independently be foreign
  // or a disjoint exact frame cell. Follow only unmodified pointer copies.
  auto disjointPrivateStores = [&](int Block, int Before, const NdVar &Address,
                                   uint16_t WriteSize, uint64_t Base,
                                   int64_t Offset, uint16_t Size) {
    if (!WriteSize || QueryResolverAnalysisIncomplete || !fixedFrameCode())
      return false;
    auto Check = [&](const auto &Self, int B, int From, const NdVar &Value,
                     unsigned Depth) -> bool {
      if (Depth >= limits::kMaxQuasiCopyDepth || Value.Size != 8 ||
          (!Value.isReg() && !Value.isTemp()) || !consumeEvidence())
        return false;
      VisitedBlocks Visited;
      Occurrences Defs;
      if (!reachingDefs(reachingDefs, B, From, Value, Visited, Defs, true) ||
          Defs.empty())
        return false;
      for (const auto &[At, I] : Defs) {
        const auto &Def = Graph.Blocks[At].Ops[I];
        uint64_t OtherBase;
        int64_t OtherOffset;
        if (canonicalFrameSlotKey(At, I, Def.Output, OtherBase, OtherOffset)) {
          if (frameCellsMayOverlap(OtherBase, OtherOffset, WriteSize, Base,
                                   Offset, Size))
            return false;
          continue;
        }
        if (mayDependOnCurrentFrameAddress(At, I + 1, Def.Output) == false)
          continue;
        if (Def.Opcode != NdOp::COPY || Def.NumInputs != 1 ||
            !Self(Self, At, I - 1, Def.Inputs[0], Depth + 1))
          return false;
      }
      return !QueryResolverAnalysisIncomplete;
    };
    return Check(Check, Block, Before, Address, 0);
  };
  // A cell's audit depends only on the graph and on the use whose reaching
  // blocks it scans (-1: every block), so it outlives one query.
  using PrivateFrameSlotKey = std::tuple<uint64_t, int64_t, uint16_t, int>;
  constexpr size_t PrivateFrameSlotKeyWork = 4;
  std::map<PrivateFrameSlotKey, bool> PrivateFrameAuditMemo;
  // The blocks that can reach the active query's use, empty until the first
  // audit asks.  An escape anywhere else cannot precede a read the query
  // resolves: every call, store or load its walk visits lies on a path to
  // that use, and no execution that leaves such a block (a landing pad that
  // resumes unwinding) comes back to it.
  std::vector<bool> ReachesActiveUse;
  std::optional<bool> FixedResumeCode;
  int ActiveUseBlock = -1;
  auto activeUseReachers = [&]() -> std::optional<bool> {
    if (!ReachesActiveUse.empty())
      return true;
    if (!ActiveValueQuery ||
        !consumeEvidence(orderedSetLookupWork(Graph.PointToOp.size())))
      return std::nullopt;
    const auto Use =
        Graph.findPoint({ActiveValueQuery->UseAddr, ActiveValueQuery->UseSeq});
    if (!Use)
      return false;
    const int UseBlock = Use->first;
    if (UseBlock < 0 || UseBlock >= static_cast<int>(Graph.Blocks.size()) ||
        !consumeEvidence(Graph.Blocks.size()))
      return false;
    std::vector<bool> Reaches(Graph.Blocks.size(), false);
    std::vector<int> Work{UseBlock};
    Reaches[UseBlock] = true;
    while (!Work.empty()) {
      const int Block = Work.back();
      Work.pop_back();
      for (int Pred : Graph.Blocks[Block].Preds) {
        if (!consumeEvidence())
          return std::nullopt;
        if (Pred < 0 || Pred >= static_cast<int>(Reaches.size()))
          return false;
        if (!Reaches[Pred]) {
          Reaches[Pred] = true;
          Work.push_back(Pred);
        }
      }
    }
    ReachesActiveUse = std::move(Reaches);
    ActiveUseBlock = UseBlock;
    return true;
  };
  // A separate case may have an alternative (for example an atomic
  // update) after the dispatch. It cannot affect the interrupted frame
  // unless it reaches the selector. For a checked KCFI handler, verify
  // every predecessor, including backedges. A VHE per-CPU offset read
  // changes neither its destination nor its effects on the private slot.
  auto stableFrameEffectsToSelector =
      [&](const AArch64LinuxKernelMetadata &Kernel) {
        if (fixedFrameCode())
          return true;
        if (FixedResumeCode)
          return *FixedResumeCode;
        FixedResumeCode = false;
        if (!CurrentImg->BytePatchRanges.empty() ||
            Kernel.AlternativeSites.empty() || activeUseReachers() != true ||
            !consumeEvidence(Graph.Blocks.size()))
          return false;
        const size_t Lookup =
            orderedSetLookupWork(Kernel.AlternativeSites.size());
        for (size_t I = 0; I < Graph.Blocks.size(); ++I) {
          if (!ReachesActiveUse[I])
            continue;
          const auto &B = Graph.Blocks[I];
          if (!B.LastInsn || B.LastInsn->Addr > InvalidVA - 4 ||
              !consumeEvidence(Lookup))
            return false;
          const va_t End = B.LastInsn->Addr + 4;
          if (Kernel.mayPatchInstructions(*CurrentImg, B.Start, End) &&
              (!consumeEvidence(Kernel.TableSize / 4) ||
               !Kernel.onlyPerCPUOffsetPatches(*CurrentImg, B.Start, End)))
            return false;
        }
        FixedResumeCode = true;
        return true;
      };
  auto currentFrameAddressesRemainPrivate =
      [&](uint64_t SlotBase, int64_t SlotOffset,
          uint16_t SlotSize) -> std::optional<bool> {
    std::optional<bool> Reachers = activeUseReachers();
    if (!Reachers)
      return std::nullopt;
    // No edge leads to a handler from what ran before it was entered.
    if (isIncomingFrame(SlotBase))
      Reachers = false;
    const PrivateFrameSlotKey Key{SlotBase, SlotOffset, SlotSize,
                                  *Reachers ? ActiveUseBlock : -1};
    if (!consumeMemoLookup(PrivateFrameSlotKeyWork,
                           PrivateFrameAuditMemo.size()))
      return std::nullopt;
    const auto Cached = PrivateFrameAuditMemo.find(Key);
    if (Cached != PrivateFrameAuditMemo.end())
      return Cached->second;
    auto publishResult = [&](bool Result) -> std::optional<bool> {
      if (!consumeMemoInsert(PrivateFrameSlotKeyWork,
                             PrivateFrameAuditMemo.size()))
        return std::nullopt;
      PrivateFrameAuditMemo.try_emplace(Key, Result);
      return Result;
    };

    auto Escapes = [&](int Block, int Before,
                       const NdVar &Value) -> std::optional<bool> {
      if (Value.Size < CurrentImg->getPointerSize())
        return false;
      const bool WasIncomplete = QueryResolverAnalysisIncomplete;
      FrameResult Address =
          FrameStates.value(resolveFrameVar(Block, Before, Value, 0));
      if (!WasIncomplete && QueryResolverAnalysisIncomplete)
        return std::nullopt;
      if (Address.K == FrameResultKind::Value) {
        const uint16_t PointerSize = CurrentImg->getPointerSize();
        if (SlotOffset > std::numeric_limits<int64_t>::max() -
                             static_cast<int64_t>(SlotSize) ||
            Address.Offset > std::numeric_limits<int64_t>::max() -
                                 static_cast<int64_t>(PointerSize))
          return std::nullopt;
        return frameCellsMayOverlap(frameBaseOf(Address.Anchor), Address.Offset,
                                    PointerSize, SlotBase, SlotOffset,
                                    SlotSize);
      }
      return mayDependOnCurrentFrameAddress(Block, Before, Value);
    };
    if (!consumeEvidence(Graph.Blocks.size()))
      return std::nullopt;
    for (int Block = 0; Block < static_cast<int>(Graph.Blocks.size());
         ++Block) {
      if (*Reachers && !ReachesActiveUse[Block])
        continue;
      const ResolverFlowBlock &B = Graph.Blocks[Block];
      for (int I = 0; I < static_cast<int>(B.Ops.size()); ++I) {
        if (!consumeEvidence())
          return std::nullopt;
        const LowOp &Op = B.Ops[I];
        auto RejectIfEscaped = [&](const NdVar &Value) {
          const std::optional<bool> Tainted = Escapes(Block, I, Value);
          if (!Tainted)
            return std::optional<bool>{};
          return std::optional<bool>{!*Tainted};
        };

        if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2) {
          const NdVar &Stored = Op.NumInputs >= 3 ? Op.Inputs[2] : Op.Inputs[1];
          const std::optional<bool> Safe = RejectIfEscaped(Stored);
          if (!Safe)
            return std::nullopt;
          if (!*Safe)
            return publishResult(false);
        }
        if ((Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
             Op.Opcode == NdOp::ATOMIC_CMPXCHG) &&
            Op.NumInputs >= 2) {
          for (int Input = 1; Input < Op.NumInputs; ++Input) {
            if (!consumeEvidence())
              return std::nullopt;
            const std::optional<bool> Safe = RejectIfEscaped(Op.Inputs[Input]);
            if (!Safe)
              return std::nullopt;
            if (!*Safe)
              return publishResult(false);
          }
        }
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          for (int Input = 0; Input < Op.NumInputs; ++Input) {
            if (!consumeEvidence())
              return std::nullopt;
            const std::optional<bool> Safe = RejectIfEscaped(Op.Inputs[Input]);
            if (!Safe)
              return std::nullopt;
            if (!*Safe)
              return publishResult(false);
          }
          if (!consumeEvidence(IntParamRegs.size()))
            return std::nullopt;
          for (uint64_t Register : IntParamRegs) {
            const std::optional<bool> Safe = RejectIfEscaped(NdVar::reg(
                Register, static_cast<uint16_t>(CurrentImg->getPointerSize())));
            if (!Safe)
              return std::nullopt;
            if (!*Safe)
              return publishResult(false);
          }
        }
        if (Op.Opcode == NdOp::RETURN || (Op.Opcode == NdOp::INTRINSIC &&
                                          intrinsicMayClobberFrameMemory(Op))) {
          for (int Input = 0; Input < Op.NumInputs; ++Input) {
            if (!consumeEvidence())
              return std::nullopt;
            const std::optional<bool> Safe = RejectIfEscaped(Op.Inputs[Input]);
            if (!Safe)
              return std::nullopt;
            if (!*Safe)
              return publishResult(false);
          }
        }
      }
    }
    return publishResult(true);
  };

  auto isKnownMemsetCall = [&](const LowOp &Op) {
    if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 || !Op.Inputs[0].isConst())
      return false;
    const va_t Target = static_cast<va_t>(Op.Inputs[0].Offset);
    if (!consumeEvidence(CurrentImg->Imports.size()) ||
        !consumeEvidence(
            orderedSetLookupWork(CurrentImg->ImportStubIndices.size())))
      return false;
    if (const Import *Imp = CurrentImg->findImportAt(Target)) {
      if (!consumeEvidence(Imp->Name.size()))
        return false;
      if (libc::isMemSetName(Imp->Name))
        return true;
    }
    if (!consumeEvidence(CurrentImg->Symbols.size()))
      return false;
    if (const Symbol *Sym =
            indexedSymbolAt(*CurrentImg, Target, ExecutableCodeOwners)) {
      if (!consumeEvidence(Sym->Name.size()))
        return false;
      if (libc::isMemSetName(Sym->Name))
        return true;
    }
    bool Found = false;
    for (const RelocationEntry &Relocation : CurrentImg->Relocations) {
      if (!consumeEvidence())
        return false;
      if (Relocation.Address != Op.Addr &&
          (Op.Addr == InvalidVA || Relocation.Address != Op.Addr + 1))
        continue;
      if (Relocation.SymbolName.empty())
        continue;
      if (!consumeEvidence(Relocation.SymbolName.size()))
        return false;
      if (!libc::isMemSetName(Relocation.SymbolName))
        continue;
      if (Found)
        return false;
      Found = true;
    }
    return Found;
  };

  resolveMemory = [&](int Block, int Before, uint64_t SlotBase,
                      int64_t SlotOffset, uint16_t Size, bool ObserveReads,
                      unsigned Depth) -> ResolverResult {
    if (Block < 0 || Block >= static_cast<int>(Graph.Blocks.size()) ||
        Before < 0 || Size == 0)
      return resolverInvalid();
    // Store-only reconstruction must also keep its nested value walks free
    // of read observations. Otherwise a loop-carried STORE can recurse back
    // through a later LOAD while its original value proof is still active.
    llvm::SaveAndRestore<bool> ReadMode(
        AllowFrameReadObservations, AllowFrameReadObservations && ObserveReads);
    constexpr size_t MemoryKeyWork = 7;
    MemoryKey Key{Block,       Before, SlotBase,
                  SlotOffset,  Size,   ResolvingPredicate,
                  ObserveReads};
    if (!consumeMemoLookup(MemoryKeyWork, MemoryMemo.size()))
      return resolverInvalid();
    auto MemoIt = MemoryMemo.find(Key);
    if (MemoIt != MemoryMemo.end()) {
      const auto &Entry = MemoIt->second;
      const auto closedCycle = [&] {
        return !ResolvingTaint && Walks.closesThroughComputation(Entry.Pending)
                   ? resolverValue(namedResolverRoot(
                         Size, "CM",
                         {Graph.Blocks[Block].Start,
                          static_cast<uint64_t>(Before), SlotBase,
                          static_cast<uint64_t>(SlotOffset), Size}))
                   : resolverCycle();
      };
      if (!Entry.Result) {
        Walks.observe(Entry.Pending);
        return closedCycle();
      }
      if (Walks.live(Entry.Pending) &&
          (Entry.Result->Kind != ResolverResultKind::Cycle ||
           !Entry.Pending.empty() ||
           Entry.Generation == ResolverMemoGeneration)) {
        Walks.observe(Entry.Pending);
        return Entry.Result->Kind == ResolverResultKind::Cycle ? closedCycle()
                                                               : *Entry.Result;
      }
    }
    if (Depth > MaxResolverDepth) {
      markResolverDepthIncomplete();
      return resolverInvalid();
    }
    if (MemoIt == MemoryMemo.end()) {
      if (!consumeMemoInsert(MemoryKeyWork, MemoryMemo.size()) ||
          !consumeEvidence(2))
        return resolverInvalid();
      MemoIt = MemoryMemo.emplace(Key).first;
    } else {
      MemoIt->second.Result.reset();
    }
    ResolverWalks::Scope Walk(Walks);
    MemoIt->second.Pending = Walk.Self;

    const ResolverFlowBlock &B = Graph.Blocks[Block];
    ResolverResult Result = resolverInvalid();
    bool Found = false;
    const bool ScanEveryOperation =
        ActiveFrameMemoryQuery &&
        !ActiveFrameMemoryQuery->AuthenticatedFrameMemcpyWriters.empty();
    for (int I = std::min(Before, static_cast<int>(B.Ops.size())) - 1; I >= 0;
         --I) {
      if (!ScanEveryOperation) {
        const auto Previous = Graph.MemoryDefinitions.previous(
            Block, B.Ops, I + 1, consumeEvidence);
        if (!Previous) {
          Found = true;
          break;
        }
        I = *Previous;
        if (I < 0)
          break;
      } else if (!consumeEvidence()) {
        Found = true;
        break;
      }
      const LowOp &Op = B.Ops[I];
      // LowIR has no callee memory-effect summary.  A call (direct, indirect,
      // or predicated) can mutate a frame slot whose address escaped earlier;
      // an opaque side-effect intrinsic such as SVC/HVC/SMC has the same
      // contract.  Do not trace a reload through either to an older STORE.
      bool AuthenticatedMemcpy = false;
      if (ActiveFrameMemoryQuery) {
        if (!consumeEvidence(ActiveFrameMemoryQuery
                                 ->AuthenticatedFrameMemcpyWriters.size())) {
          Found = true;
          break;
        }
        AuthenticatedMemcpy = std::any_of(
            ActiveFrameMemoryQuery->AuthenticatedFrameMemcpyWriters.begin(),
            ActiveFrameMemoryQuery->AuthenticatedFrameMemcpyWriters.end(),
            [&](const JumpTableValueOccurrence &Writer) {
              return Writer.Addr == Op.Addr && Writer.Seq == Op.Seq;
            });
      }
      const auto Kind = detail::resolverMemoryCandidate(Op);
      using MemoryCandidate = detail::ResolverMemoryCandidate;
      if (Kind == MemoryCandidate::OrderedAccess) {
        // Synchronization may change escaped frame memory. Reuse the call
        // and unknown-store proofs only for an unescaped frame slot and a
        // known access whose address cannot derive from this activation.
        if (ActiveValueQuery &&
            ActiveValueQuery->AllowPrivateFrameMemoryAcrossCalls &&
            CurrentImg->Arch == Arch::AArch64) {
          if (const NdVar *Address = orderedAArch64Address(Op)) {
            const auto Private =
                currentFrameAddressesRemainPrivate(SlotBase, SlotOffset, Size);
            if (Private && *Private) {
              const auto Derived =
                  mayDependOnCurrentFrameAddress(Block, I, *Address);
              if (Derived && !*Derived)
                continue;
            }
          }
        }
        Found = true;
        Result = resolverInvalid();
        break;
      }
      if (AuthenticatedMemcpy) {
        if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) {
          Found = true;
          Result = resolverInvalid();
          break;
        }
        const std::optional<bool> Guarded = instructionIsGuarded(Op.Addr);
        if (!Guarded) {
          Found = true;
          break;
        }
        if (*Guarded) {
          Found = true;
          Result = resolverInvalid();
          break;
        }
        Found = true;
        ResolverRootKey Root;
        if (!makeResolverRootKey(Root, "MCPY",
                                 {Op.Addr, static_cast<uint64_t>(Op.Seq),
                                  SlotBase, static_cast<uint64_t>(SlotOffset),
                                  Size},
                                 consumeEvidence, &EvidenceBudgetExhausted)) {
          Result = resolverInvalid();
          break;
        }
        Result = resolverValue(
            budgetedResolverRoot(Size, Root.view(), consumeEvidence));
        break;
      }
      if (Kind == MemoryCandidate::Read) {
        // A completed ordinary read observes the cell's value even when an
        // older call prevents proving who initialized it. Only the fallback
        // value walk uses this fact; writer authentication stays store-only.
        const auto Memory = lowMemoryOperands(Op);
        if (!ObserveReads || !Memory.Complete || Memory.AccessSize != Size ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            (!Op.Output.isReg() && !Op.Output.isTemp()))
          continue;
        const auto Guarded = instructionIsGuarded(Op.Addr);
        if (!Guarded) {
          Found = true;
          break;
        }
        if (*Guarded)
          continue;
        uint64_t ReadBase = InvalidVA;
        int64_t ReadOffset = 0;
        if (!canonicalFrameSlotKey(Block, I - 1, *Memory.Address, ReadBase,
                                   ReadOffset) ||
            ReadBase != SlotBase || ReadOffset != SlotOffset)
          continue;
        Found = true;
        const auto Observed = resolveValue(Block, I + 1, Op.Output, Depth + 1);
        // A recurrence through a read is not a transparent CFG backedge.
        // Reuse only the actual resolved output, never a pending cycle.
        Result = Observed.Kind == ResolverResultKind::Value && Observed.Value &&
                         Observed.Value->Size == Size
                     ? Observed
                     : resolverInvalid();
        break;
      }
      const bool IsCall = Kind == MemoryCandidate::Call;
      const bool IsStore = Kind == MemoryCandidate::Store && Op.NumInputs >= 2;
      const bool IsAtomic =
          Kind == MemoryCandidate::Atomic && Op.NumInputs >= 1;
      const bool ClobberingIntrinsic = intrinsicMayClobberFrameMemory(Op);
      // The exact writer check above also rejects malformed authenticated
      // occurrences. Once it has run, pure operations need no call handling.
      if (!IsCall && !IsStore && !IsAtomic && !ClobberingIntrinsic)
        continue;
      // A known memset is not an opaque whole-frame clobber when its exact
      // destination and byte count prove a disjoint frame interval at this
      // CALL point.  This is needed for clang's five-entry local computed-goto
      // staging shape: immutable entries are first spilled to a scratch range,
      // memset clears the final table range, and later LOAD/STORE pairs copy
      // scratch into that table.  Skipping the call by name alone would be
      // unsound, so guarded calls, stack ABIs, non-frame destinations,
      // non-scalar lengths, overflow, and any overlap all retain the ordinary
      // call barrier below.  A raw ownerless immediate may still carry
      // Unknown provenance in early LowIR; the known size_t argument position
      // gives that exact constant its numeric meaning.  Any relocation-backed
      // or owner-carrying address constant remains ineligible.
      bool ExactDisjointMemset = false;
      const bool KnownMemset = isKnownMemsetCall(Op);
      std::optional<bool> MemsetGuarded = false;
      if (KnownMemset)
        MemsetGuarded = instructionIsGuarded(Op.Addr);
      if (!MemsetGuarded) {
        Found = true;
        break;
      }
      if (KnownMemset && !*MemsetGuarded && IntParamRegs.size() >= 3 &&
          CurrentImg->getPointerSize() != 0) {
        const uint16_t PointerSize = CurrentImg->getPointerSize();
        const NdVar Destination = NdVar::reg(IntParamRegs[0], PointerSize);
        const NdVar Length = NdVar::reg(IntParamRegs[2], PointerSize);
        uint64_t DestinationBase = InvalidVA;
        int64_t DestinationOffset = 0;
        const ResolverResult LengthValue =
            resolveValue(Block, I, Length, Depth + 1);
        const bool HasDestination = canonicalFrameSlotKey(
            Block, I - 1, Destination, DestinationBase, DestinationOffset);
        const bool NumericLength =
            LengthValue.Kind == ResolverResultKind::Value &&
            LengthValue.Value &&
            LengthValue.Value->K == ResolverValueExpr::Kind::Constant &&
            (LengthValue.Value->Provenance ==
                 ConstantAddressProvenance::Scalar ||
             (LengthValue.Value->Provenance ==
                  ConstantAddressProvenance::Unknown &&
              LengthValue.Value->AddressOwnerVA == InvalidVA));
        if (HasDestination && DestinationBase == SlotBase && NumericLength &&
            LengthValue.Value->Size == PointerSize &&
            LengthValue.Value->Constant <=
                static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
          const int64_t ByteCount =
              static_cast<int64_t>(LengthValue.Value->Constant);
          const std::optional<int64_t> DestinationEnd = stackCheckedOffset(
              DestinationOffset, ByteCount, /*Subtract=*/false);
          const std::optional<int64_t> SlotEnd = stackCheckedOffset(
              SlotOffset, static_cast<int64_t>(Size), /*Subtract=*/false);
          ExactDisjointMemset =
              DestinationEnd && SlotEnd &&
              (*DestinationEnd <= SlotOffset || *SlotEnd <= DestinationOffset);
        }
      }
      if (ExactDisjointMemset)
        continue;
      // A Linux WARN or a checked KCFI break resumes with its exception
      // frame below the interrupted SP. The privacy walk includes the
      // target and type register inputs of the KCFI handler.
      // Only an unescaped local spill inside the live activation can use
      // this fact. Keep the BRK, its continuation and its memory clobber.
      if (ClobberingIntrinsic && ActiveValueQuery &&
          ActiveValueQuery->AllowPrivateFrameMemoryAcrossCalls &&
          CurrentImg->Arch == Arch::AArch64 && CurrentImg->AArch64LinuxKernel &&
          SlotBase == TRI.StackPointer && SlotOffset <= -int64_t(Size)) {
        const auto &Kernel = *CurrentImg->AArch64LinuxKernel;
        const bool Resume =
            (isLinuxCFIBreak(Op) && stableFrameEffectsToSelector(Kernel)) ||
            (Op.NumInputs == 2 && Op.Inputs[0].isConst() &&
             Op.Inputs[0].Offset == static_cast<uint64_t>(Intrinsic::Brk) &&
             Op.Inputs[1].isConst() &&
             Op.Inputs[1].Offset == kAArch64LinuxBugBreakCode &&
             consumeEvidence(
                 orderedSetLookupWork(Kernel.WarningSites.size())) &&
             consumeEvidence(CurrentImg->BytePatchRanges.size() * 2) &&
             Kernel.isWarningAt(Op.Addr, *CurrentImg) && fixedFrameCode());
        uint64_t Base;
        int64_t SP;
        if (Resume &&
            canonicalFrameSlotKey(Block, I - 1,
                                  NdVar::reg(TRI.StackPointer, TRI.PointerSize),
                                  Base, SP) &&
            Base == SlotBase && SP <= SlotOffset &&
            currentFrameAddressesRemainPrivate(SlotBase, SlotOffset, Size) ==
                true)
          continue;
      }
      bool PrivateFrameCall = false;
      if (IsCall && ActiveValueQuery &&
          ActiveValueQuery->AllowPrivateFrameMemoryAcrossCalls) {
        const std::optional<bool> Private =
            currentFrameAddressesRemainPrivate(SlotBase, SlotOffset, Size);
        if (!Private) {
          Found = true;
          break;
        }
        PrivateFrameCall = *Private;
      }
      if (PrivateFrameCall)
        continue;
      // An original register-offset STR has two address inputs, not
      // the one address of an ordinary STORE. Prove a foreign address
      // or a disjoint frame interval, and require the same private slot.
      if (ClobberingIntrinsic && ActiveValueQuery &&
          ActiveValueQuery->AllowPrivateFrameMemoryAcrossCalls &&
          CurrentImg->Arch == Arch::AArch64 && !Op.Output.Size &&
          lowAArch64AddressMemoryShapeIsValid(Op)) {
        const auto Store = aarch64AddressMemoryInstruction(
            Op.Inputs[kAddressMemoryWordOperand + 1].Offset);
        if (Store->hasRegisterIndex() && !Store->stackBase() &&
            !Store->isVector() &&
            currentFrameAddressesRemainPrivate(SlotBase, SlotOffset, Size) ==
                true) {
          const NdVar &Base = Op.Inputs[kAddressMemoryBaseOperand + 1];
          if (mayDependOnCurrentFrameAddress(Block, I, Base) == false &&
              mayDependOnCurrentFrameAddress(
                  Block, I, Op.Inputs[kAddressMemoryIndexOperand + 1]) == false)
            continue;
          const auto Written = boundedFrameStoreRange(
              Block, I - 1, Base, Store->accessBytes(), &Op);
          if (Written &&
              !frameCellsMayOverlap(
                  Written->Base, Written->Begin,
                  static_cast<uint64_t>(Written->End - Written->Begin),
                  SlotBase, SlotOffset, Size))
            continue;
        }
      }
      if (IsCall || ClobberingIntrinsic ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
        Found = true;
        Result = resolverInvalid();
        break;
      }
      const NdVar &Address =
          IsAtomic ? Op.Inputs[0]
                   : (Op.NumInputs >= 3 ? Op.Inputs[1] : Op.Inputs[0]);
      uint64_t StoreBase = InvalidVA;
      int64_t StoreOffset = 0;
      if (!canonicalFrameSlotKey(Block, I - 1, Address, StoreBase,
                                 StoreOffset)) {
        // An unknown pointer, a SELECT/PHI with any unproved arm, or another
        // unsupported address form may alias the queried frame slot.  Only an
        // occurrence-local exact non-frame address plus scalar arithmetic is
        // disjoint evidence, as is a bounded-index frame store whose whole
        // interval misses the slot; everything else kills the reaching spill.
        if (!definitelyNonFrameAddress(B.Ops, I - 1, Address)) {
          const uint16_t WriteSize =
              IsStore ? (Op.NumInputs >= 3 ? Op.Inputs[2] : Op.Inputs[1]).Size
                      : Op.Output.Size;
          const auto Written =
              boundedFrameStoreRange(Block, I - 1, Address, WriteSize);
          if (!Written || Written->End < Written->Begin ||
              frameCellsMayOverlap(
                  Written->Base, Written->Begin,
                  static_cast<uint64_t>(Written->End - Written->Begin),
                  SlotBase, SlotOffset, Size)) {
            // The ABI fact that makes calls transparent to a private cell
            // covers this store too: while no current-frame address can reach
            // the cell, a pointer no such address flows into cannot name it.
            std::optional<bool> Foreign = false;
            if (ActiveValueQuery &&
                ActiveValueQuery->AllowPrivateFrameMemoryAcrossCalls) {
              Foreign = currentFrameAddressesRemainPrivate(SlotBase, SlotOffset,
                                                           Size);
              if (Foreign && *Foreign) {
                const std::optional<bool> Derived =
                    mayDependOnCurrentFrameAddress(Block, I, Address);
                Foreign =
                    Derived ? std::optional<bool>{!*Derived} : std::nullopt;
                if (IsStore && Derived && *Derived)
                  Foreign =
                      disjointPrivateStores(Block, I - 1, Address, WriteSize,
                                            SlotBase, SlotOffset, Size);
              }
            }
            if (!Foreign) {
              Found = true;
              break;
            }
            if (*Foreign)
              continue;
            Found = true;
            Result = resolverInvalid();
            break;
          }
        }
        continue;
      }
      const NdVar &Stored =
          IsStore ? (Op.NumInputs >= 3 ? Op.Inputs[2] : Op.Inputs[1])
                  : Op.Output;
      const uint16_t StoredSize = Stored.Size;
      if (StoredSize == 0) {
        Found = true;
        Result = resolverInvalid();
        break;
      }
      // Every key is canonical to the incoming SP or to one realignment's
      // anchor.  A cell of another anchor is skipped only when the bounds of
      // both anchors keep the two cells apart; any other write may alias.
      if (StoreBase != SlotBase) {
        if (!frameCellsMayOverlap(StoreBase, StoreOffset, StoredSize, SlotBase,
                                  SlotOffset, Size))
          continue;
        Found = true;
        Result = resolverInvalid();
        break;
      }
      const std::optional<int64_t> StoreEndOpt = stackCheckedOffset(
          StoreOffset, static_cast<int64_t>(StoredSize), false);
      const std::optional<int64_t> LoadEndOpt =
          stackCheckedOffset(SlotOffset, static_cast<int64_t>(Size), false);
      if (!StoreEndOpt || !LoadEndOpt) {
        Found = true;
        Result = resolverInvalid();
        break;
      }
      const int64_t StoreEnd = *StoreEndOpt;
      const int64_t LoadEnd = *LoadEndOpt;
      if (StoreEnd <= SlotOffset || LoadEnd <= StoreOffset)
        continue;
      Found = true;
      // Every atomic RMW is a memory definition.  Modeling XCHG/ADD/CMPXCHG
      // precisely is unnecessary for value-identity proof: an overlapping
      // update (predicated or unconditional) invalidates the older spill.
      if (IsAtomic) {
        Result = resolverInvalid();
        break;
      }
      if (StoreOffset > SlotOffset || StoreEnd < LoadEnd) {
        Result = resolverInvalid();
        break;
      }
      if (ActiveFrameMemoryQuery) {
        if (!consumeEvidence(ActiveFrameMemoryQuery
                                 ->AuthenticatedFrameStoreWriters.size())) {
          Result = resolverInvalid();
          break;
        }
        if (std::none_of(
                ActiveFrameMemoryQuery->AuthenticatedFrameStoreWriters.begin(),
                ActiveFrameMemoryQuery->AuthenticatedFrameStoreWriters.end(),
                [&](const JumpTableValueOccurrence &Writer) {
                  return Writer.Addr == Op.Addr && Writer.Seq == Op.Seq;
                })) {
          Result = resolverInvalid();
          break;
        }
      }
      ResolverResult StoredValue = resolveOperand(Block, I, Stored, Depth + 1);
      if (StoredValue.Kind != ResolverResultKind::Value) {
        // A cycle propagated through an actual STORE is a loop-carried memory
        // definition, not a transparent CFG back-edge.  Treating it as a raw
        // cycle would let an earlier spill survive a recurrence that may write
        // a different value on every iteration.
        Result = resolverInvalid();
        break;
      }
      Result = resolverValue(resolverSlice(
          StoredValue.Value, static_cast<uint16_t>(SlotOffset - StoreOffset),
          Size, consumeEvidence, &EvidenceBudgetExhausted));
      const std::optional<bool> Guarded = instructionIsGuarded(Op.Addr);
      if (!Guarded) {
        Result = resolverInvalid();
        break;
      }
      if (*Guarded) {
        ResolverResult Old = resolveMemory(Block, I, SlotBase, SlotOffset, Size,
                                           ObserveReads, Depth + 1);
        if (!consumeEvidence(4)) {
          Result = resolverInvalid();
          break;
        }
        const std::array<ResolverResult, 2> MergeInputs = {Old, Result};
        Result =
            mergeResolverResults(MergeInputs, {}, false, GraphWorkBudget,
                                 consumeEvidence, &EvidenceBudgetExhausted);
      }
      break;
    }

    if (!Found) {
      llvm::SmallVector<ResolverResult, 2> Incoming;
      const size_t IncomingCount = B.Preds.size() + size_t(IsRootBlock[Block]);
      if (!consumeEvidenceProduct(IncomingCount, 2) || !consumeEvidence(2)) {
        MemoryMemo.erase(MemoIt);
        ++ResolverMemoGeneration;
        return resolverInvalid();
      }
      Incoming.reserve(IncomingCount);
      // A proof root also has an invocation-entry arm, even with back edges.
      // Its incoming memory is unknown until a writer before this use defines
      // it. A later iteration's STORE cannot initialize the first iteration.
      if (IsRootBlock[Block])
        Incoming.push_back(resolverInvalid());
      for (int Pred : B.Preds) {
        if (!consumeEvidence(2)) {
          Incoming.clear();
          break;
        }
        ResolverResult IncomingValue =
            resolveMemory(Pred, static_cast<int>(Graph.Blocks[Pred].Ops.size()),
                          SlotBase, SlotOffset, Size, ObserveReads, Depth + 1);
        IncomingValue =
            constrainOnEdge(std::move(IncomingValue), Pred, Block, Depth);
        if (EvidenceBudgetExhausted) {
          Incoming.clear();
          break;
        }
        Incoming.push_back(std::move(IncomingValue));
      }
      if (Incoming.empty()) {
        Result = resolverInvalid();
      } else {
        ResolverRootKey MergeRoot;
        Result =
            makeResolverRootKey(
                MergeRoot, "M",
                {B.Start, SlotBase, static_cast<uint64_t>(SlotOffset)},
                consumeEvidence, &EvidenceBudgetExhausted,
                /*Materialize=*/Incoming.size() > 1)
                ? mergeResolverResults(
                      Incoming, MergeRoot.view(),
                      /*IgnoreTransparentCycles=*/true, GraphWorkBudget,
                      consumeEvidence, &EvidenceBudgetExhausted,
                      /*CompareAddressArithmetic=*/false,
                      ActiveValueQuery &&
                          ActiveValueQuery->Relation ==
                              JumpTableValueRelation::JoinedUnsignedFeasibleSet)
                : resolverInvalid();
      }
    }
    if (Result.Kind != ResolverResultKind::Cycle)
      ++ResolverMemoGeneration;
    MemoIt->second = {Result, ResolverMemoGeneration, Walk.finish()};
    return Result;
  };

  resolveValue = [&](int Block, int Before, const NdVar &V,
                     unsigned Depth) -> ResolverResult {
    if (Block < 0 || Block >= static_cast<int>(Graph.Blocks.size()) ||
        Before < 0 || V.Size == 0 || (!V.isReg() && !V.isTemp()))
      return resolverInvalid();
    ValueKey Key{Block,
                 Before,
                 static_cast<uint8_t>(V.Space),
                 V.Offset,
                 V.Size,
                 ResolvingPredicate,
                 AllowFrameReadObservations};
    if (!consumeMemoLookup(ValueKeyWork, ValueMemo.size()))
      return resolverInvalid();
    auto MemoIt = ValueMemo.find(Key);
    if (MemoIt != ValueMemo.end()) {
      const auto &Entry = MemoIt->second.Walk;
      // A cycle a merge may drop is a value passing through unchanged. Reached
      // through a computation it is that computation's update, so
      // `i = merge(0, i + 1)` has an arm of unknown value and cannot read as
      // {0, 1}. Naming the arm by this state keeps every read of the merge the
      // same value for a proof of the arithmetic around it. A taint query only
      // asks what a value reaches, and this arm is the walk already under way.
      const auto closedCycle = [&] {
        if (!ResolvingTaint && Walks.closesThroughComputation(Entry.Pending))
          return resolverValue(namedResolverRoot(
              V.Size, "CV",
              {Graph.Blocks[Block].Start, static_cast<uint64_t>(Before),
               static_cast<uint64_t>(V.Space), V.Offset, V.Size}));
        // Only a hit on the active definition closes a cycle of V. A
        // completed walk may have copied a different lane's cycle token:
        // two restores of that saved value must see the very same token.
        return Entry.Result ? *Entry.Result : resolverCycle(&V);
      };
      if (!Entry.Result) {
        Walks.observe(Entry.Pending);
        return closedCycle();
      }
      if (Walks.live(Entry.Pending) &&
          (Entry.Result->Kind != ResolverResultKind::Cycle ||
           !Entry.Pending.empty() ||
           Entry.Generation == ResolverMemoGeneration)) {
        Walks.observe(Entry.Pending);
        return Entry.Result->Kind == ResolverResultKind::Cycle ? closedCycle()
                                                               : *Entry.Result;
      }
    }
    // A bounded recursive walk may revisit an exact active state at the depth
    // boundary.  Consult the prepaid memo first so that back edges close as a
    // cycle; only a genuinely new state beyond the limit is incomplete.
    if (Depth > MaxResolverDepth) {
      markResolverDepthIncomplete();
      return resolverInvalid();
    }
    if (MemoIt == ValueMemo.end()) {
      if (!consumeMemoInsert(ValueKeyWork, ValueMemo.size()) ||
          !consumeEvidence(2))
        return resolverInvalid();
      MemoIt = ValueMemo.emplace(Key).first;
    } else {
      MemoIt->second.Walk.Result.reset();
    }
    ResolverWalks::Scope Walk(Walks, &V);
    MemoIt->second.Walk.Pending = Walk.Self;

    const ResolverFlowBlock &B = Graph.Blocks[Block];
    const LaneView Query = viewOf(V);
    ResolverResult Result = resolverInvalid();
    bool Found = false;
    const int End = std::min(Before, static_cast<int>(B.Ops.size()));
    auto &First = MemoIt->second.FirstWriter;
    for (int I = End - 1; I >= 0; --I) {
      std::optional<int> Previous;
      if (I + 1 == End && First) {
        Previous = detail::ResolverDefinitionCache::replay(End, *First,
                                                           consumeEvidence);
      } else {
        Previous = Graph.Definitions.previous(Block, B.Ops, I + 1, V, Query,
                                              TRI, LaneViews, consumeEvidence);
        if (I + 1 == End)
          First = Previous;
      }
      if (!Previous) {
        Found = true;
        break;
      }
      I = *Previous;
      if (I < 0)
        break;
      const LowOp &Def = B.Ops[I];
      const LaneView Output = viewOf(Def.Output);
      if ((Def.Opcode == NdOp::CALL || Def.Opcode == NdOp::INDIR_CALL) &&
          V.isReg()) {
        const bool CallDefinesQuery = writesLane(Def, Output, Query);
        const bool QueryPreserved = callPreservesLane(Def, Query);
        // CALL LowIR only names explicit results.  Every other caller-saved
        // byte lane is an implicit definition and therefore a hard reaching-
        // value barrier.  This also keeps a predicated call fail closed: the
        // taken path may clobber the lane even though the untaken path does
        // not.
        if (!CallDefinesQuery && !QueryPreserved) {
          Found = true;
          Result = resolverInvalid();
          break;
        }
      }
      if (!writesLane(Def, Output, Query))
        continue;
      const uint32_t OBegin = Output.Begin;
      const uint32_t OEnd = OBegin + Output.Size;
      const uint32_t QBegin = Query.Begin;
      const uint32_t QEnd = QBegin + Query.Size;
      const bool ZeroWrite =
          Def.Output.isReg() &&
          TRI.writeZeroExtends(Def.Output.Offset, Def.Output.Size);
      const bool Overlaps = OBegin < QEnd && QBegin < OEnd;
      Found = true;
      if (Def.Opcode != NdOp::COPY && Def.Opcode != NdOp::INT_ZEXT &&
          Def.Opcode != NdOp::INT_SEXT && Def.Opcode != NdOp::SUBBYTES &&
          Def.Opcode != NdOp::LOAD && !originalAArch64TableLoad(Def))
        Walk.readComputationInputs();

      ResolverValue Full;
      bool MatchedDefinedAlternative = false;
      if (ActiveValueQuery &&
          ActiveValueQuery->UseDefinedAlternativesAsOccurrenceRoots) {
        const size_t Lookup =
            orderedSetLookupWork(DefinedOccurrenceRoots.size());
        if (!consumeEvidenceProduct(DefinedOccurrenceRootKeyWork, Lookup)) {
          Result = resolverInvalid();
          break;
        }
        MatchedDefinedAlternative = DefinedOccurrenceRoots.count(
            definedOccurrenceRootKey(Def.Addr, Def.Seq, Def.Output));
        if (MatchedDefinedAlternative) {
          Full = namedResolverRoot(Def.Output.Size, "D",
                                   {Def.Addr, static_cast<uint64_t>(Def.Seq),
                                    static_cast<unsigned>(Def.Output.Space),
                                    Def.Output.Offset, Def.Output.Size});
          if (!Full) {
            Result = resolverInvalid();
            break;
          }
        }
      }
      bool PreserveExactGuestPointerLane = false;
      if (MatchedDefinedAlternative) {
        // The exact producer occurrence is the complete target-role value.
        // Its input expression belongs to the separately authenticated
        // address/transform role and is deliberately not traversed here.
      } else if ((Def.Opcode == NdOp::COPY || Def.Opcode == NdOp::INT_ZEXT ||
                  Def.Opcode == NdOp::INT_SEXT) &&
                 Def.NumInputs >= 1) {
        // A word copy or a word sign extension preserves just the queried
        // pointer lane. Do not propagate that equality to the high half.
        const bool WordView =
            CurrentImg && hasMIPS32BitAddressIn64BitGPR(CurrentImg->Arch) &&
            Query.Begin == Output.Begin && Query.Size == sizeof(uint32_t) &&
            Def.Output.Size == sizeof(uint64_t);
        NdVar InputView = Def.Inputs[0];
        if (WordView && Def.Opcode == NdOp::COPY &&
            InputView.Size == sizeof(uint64_t))
          InputView.Size = Query.Size;
        ResolverResult Input = applyNumericOperandRole(
            Def, 0, resolveOperand(Block, I, InputView, Depth + 1));
        if (Input.Kind == ResolverResultKind::Value) {
          PreserveExactGuestPointerLane =
              (WordView &&
               (Def.Opcode == NdOp::COPY || Def.Opcode == NdOp::INT_SEXT) &&
               InputView.Size == Query.Size) ||
              (Def.Opcode == NdOp::INT_ZEXT && CurrentImg &&
               Def.Inputs[0].Size == CurrentImg->getPointerSize() &&
               Def.Output.Size > Def.Inputs[0].Size &&
               Query.Begin == Output.Begin && Query.Size == Def.Inputs[0].Size);
          if (PreserveExactGuestPointerLane)
            // x86-32 computes an effective address modulo the complete
            // 32-bit guest-pointer domain and then widens it to the internal
            // VA container.  Reading that same low guest lane is the original
            // value occurrence, including its relocation owner.  Routing the
            // constant through generic extend+slice would incorrectly demote
            // an exact GOTOFF address to AddressFragment.
            Full = Input.Value;
          else if (Def.Opcode == NdOp::INT_ZEXT)
            Full = resolverExtend(Input.Value, Def.Output.Size, false,
                                  consumeEvidence, &EvidenceBudgetExhausted);
          else if (Def.Opcode == NdOp::INT_SEXT)
            Full = resolverExtend(Input.Value, Def.Output.Size, true,
                                  consumeEvidence, &EvidenceBudgetExhausted);
          else if (Def.Inputs[0].Size == Def.Output.Size)
            Full = Input.Value;
          else if (Def.Inputs[0].Size < Def.Output.Size)
            Full = resolverExtend(Input.Value, Def.Output.Size, false,
                                  consumeEvidence, &EvidenceBudgetExhausted);
          else
            Full = resolverSlice(Input.Value, 0, Def.Output.Size,
                                 consumeEvidence, &EvidenceBudgetExhausted);
        } else if (Input.Kind == ResolverResultKind::Cycle &&
                   Def.Opcode == NdOp::COPY && Def.NumInputs >= 1 &&
                   Def.Inputs[0].Size == Def.Output.Size &&
                   Def.Output.Size != 0 && OBegin == QBegin && OEnd == QEnd &&
                   (Input.HasCycleLane
                        ? Input.CycleSize == Def.Output.Size
                        : (Def.Inputs[0].Space == Def.Output.Space &&
                           Def.Inputs[0].Offset == Def.Output.Offset))) {
          // The token names the lane already on the stack.  Saving that
          // value in another register and copying it back does not produce
          // a new value.  The query has to be that whole copied lane; a
          // narrower read stays a different value.  An untagged cycle has
          // no lane to follow across registers.  Leave Full empty so the
          // unmodelled-operation fallback below does not replace the token
          // with a transform of an unknown input.
          Result = Input.HasCycleLane ? Input : resolverCycle();
        }
      } else if (Def.Opcode == NdOp::SUBBYTES && Def.NumInputs >= 2 &&
                 Def.Inputs[1].isConst()) {
        if (Def.Inputs[1].Offset <= std::numeric_limits<uint16_t>::max()) {
          const uint16_t SliceOffset =
              static_cast<uint16_t>(Def.Inputs[1].Offset);
          NdVar InputView = Def.Inputs[0];
          const bool IsGuestPointerLane =
              SliceOffset == 0 && CurrentImg->getPointerSize() != 0 &&
              Def.Output.Size == CurrentImg->getPointerSize() &&
              InputView.Size > Def.Output.Size;
          // Resolve only the bytes SUBBYTES actually consumes.  This is
          // essential on i386, where LowIR holds an effective address in an
          // eight-byte physical container whose synthetic upper lane has no
          // guest meaning.  Low-lane modular arithmetic is independently
          // evaluated below, so no unknown high lane can erase an exact
          // relocation occurrence.
          if (IsGuestPointerLane)
            InputView.Size = Def.Output.Size;
          ResolverResult Input = resolveOperand(Block, I, InputView, Depth + 1);
          if (Input.Kind == ResolverResultKind::Value)
            Full =
                IsGuestPointerLane
                    ? Input.Value
                    : resolverSlice(Input.Value, SliceOffset, Def.Output.Size,
                                    consumeEvidence, &EvidenceBudgetExhausted);
        }
      } else if ((Def.Opcode == NdOp::INT_ADD || Def.Opcode == NdOp::INT_SUB) &&
                 Def.NumInputs >= 2 && Def.Output.Size <= sizeof(uint64_t)) {
        uint16_t EvalSize = Def.Output.Size;
        NdVar LeftInput = Def.Inputs[0];
        NdVar RightInput = Def.Inputs[1];
        if (Query.Begin == Output.Begin && Query.Size < Def.Output.Size &&
            Query.Size == CurrentImg->getPointerSize()) {
          EvalSize = Query.Size;
          if (LeftInput.Size > EvalSize)
            LeftInput.Size = EvalSize;
          if (RightInput.Size > EvalSize)
            RightInput.Size = EvalSize;
        }
        ResolverResult Left = applyNumericOperandRole(
            Def, 0, resolveOperand(Block, I, LeftInput, Depth + 1));
        ResolverResult Right = applyNumericOperandRole(
            Def, 1, resolveOperand(Block, I, RightInput, Depth + 1));
        if (Left.Kind == ResolverResultKind::Value &&
            Right.Kind == ResolverResultKind::Value && Left.Value &&
            Right.Value) {
          auto IsSameWidthScalarZero = [&](const ResolverValue &Value) {
            return Value && Value->Size == EvalSize &&
                   Value->K == ResolverValueExpr::Kind::Constant &&
                   Value->Constant == 0 &&
                   Value->Provenance == ConstantAddressProvenance::Scalar;
          };
          // Preserve the exact value occurrence across an authenticated
          // model-zero add/sub.  i386 PIC materializes the GOT base through a
          // GOTPC relocation; the resolver above proves that exact chain is
          // scalar zero in the ET_REL image.  Treating x+0 as an opaque
          // transform breaks both the table-address role and LOAD-to-branch
          // role, while accepting an arbitrary numeric/address fragment here
          // would be unsound after relinking.  Requiring the same arithmetic
          // width and Scalar provenance keeps this a pure machine-semantic
          // identity rather than a provenance upgrade.
          if (Def.Opcode == NdOp::INT_ADD &&
              IsSameWidthScalarZero(Left.Value) &&
              Right.Value->Size == EvalSize) {
            Full = Right.Value;
          } else if (IsSameWidthScalarZero(Right.Value) &&
                     Left.Value->Size == EvalSize) {
            Full = Left.Value;
          } else if (Left.Value->K == ResolverValueExpr::Kind::Constant &&
                     Right.Value->K == ResolverValueExpr::Kind::Constant) {
            const uint64_t Value =
                Def.Opcode == NdOp::INT_ADD
                    ? Left.Value->Constant + Right.Value->Constant
                    : Left.Value->Constant - Right.Value->Constant;
            ConstantAddressProvenance Provenance =
                ConstantAddressProvenance::Scalar;
            uint64_t Owner = InvalidVA;
            const bool LeftAddress =
                isExactAddressProvenance(Left.Value->Provenance);
            const bool RightAddress =
                isExactAddressProvenance(Right.Value->Provenance);
            const bool LeftFragment =
                Left.Value->Provenance ==
                ConstantAddressProvenance::AddressFragment;
            const bool RightFragment =
                Right.Value->Provenance ==
                ConstantAddressProvenance::AddressFragment;
            const bool LeftScalar =
                Left.Value->Provenance == ConstantAddressProvenance::Scalar;
            const bool RightScalar =
                Right.Value->Provenance == ConstantAddressProvenance::Scalar;
            auto ExactI386ModelZeroOccurrence =
                [&]() -> const RelocatedInstructionScalarModelOccurrence * {
              if (!CurrentImg || !CurrentImg->isELF() ||
                  CurrentImg->Arch != Arch::X86 ||
                  CurrentImg->getPointerSize() != 4)
                return nullptr;
              if (!consumeEvidence(orderedSetLookupWork(Insns.size())))
                return nullptr;
              const auto InsnIt = Insns.find(Def.Addr);
              if (InsnIt == Insns.end() || InsnIt->second.Size == 0 ||
                  InsnIt->second.Size > InvalidVA - Def.Addr)
                return nullptr;
              const va_t End = Def.Addr + InsnIt->second.Size;
              const RelocatedInstructionScalarModelOccurrence *Exact = nullptr;
              for (const RelocatedInstructionScalarModelOccurrence &Model :
                   RelocatedInstructionScalarModelOccurrences) {
                if (!consumeEvidence())
                  return nullptr;
                if (Model.Model != RelocatedInstructionScalarModelOccurrence::
                                       ModelKind::I386ELFGOTBaseZero ||
                    Model.InstructionAddr != Def.Addr ||
                    Model.OpSeq != Def.Seq ||
                    Model.OutputOpcode != Def.Opcode ||
                    Model.OutputWitness != Def.Output ||
                    Model.Width != EvalSize ||
                    Model.OutputWitness.Size != EvalSize ||
                    Model.FieldVA < Def.Addr || Model.FieldVA >= End)
                  continue;
                if (!consumeEvidence(orderedSetLookupWork(
                        CurrentImg->I386GOTPCFields.size())))
                  return nullptr;
                if (!CurrentImg->I386GOTPCFields.count(Model.FieldVA))
                  continue;
                if (Exact)
                  return nullptr;
                Exact = &Model;
              }
              return Exact;
            };
            auto OwnerContains = [&](uint64_t Candidate,
                                     uint64_t Owner) -> bool {
              if (Owner == InvalidVA)
                return false;
              if (!consumeEvidenceSum({CurrentImg->Segments.size(),
                                       CurrentImg->Sections.size()}))
                return false;
              if (const Section *Sec = CurrentImg->getSectionFor(Owner))
                return Sec->Size <= InvalidVA - Sec->VA &&
                       Candidate >= Sec->VA && Candidate < Sec->VA + Sec->Size;
              if (!consumeEvidence(CurrentImg->Segments.size()))
                return false;
              if (const Segment *Seg = CurrentImg->getSegmentFor(Owner))
                return Seg->Size <= InvalidVA - Seg->VA &&
                       Candidate >= Seg->VA && Candidate < Seg->VA + Seg->Size;
              return false;
            };
            auto ExactOwnerProvenance = [&](uint64_t Candidate) {
              if (!consumeExecutableOwnerQuery())
                return ConstantAddressProvenance::Address;
              if (CurrentImg->hasExecutableCodeOwnerAt(Candidate,
                                                       ExecutableCodeOwners))
                return ConstantAddressProvenance::CodeAddress;
              if (!consumeObjectDataQuery())
                return ConstantAddressProvenance::Address;
              if (CurrentImg->hasObjectDataProvenance(Candidate))
                return ConstantAddressProvenance::DataAddress;
              return ConstantAddressProvenance::Address;
            };
            const RelocatedInstructionScalarModelOccurrence *I386Model =
                ExactI386ModelZeroOccurrence();
            auto ExactAddressOutputOccurrence =
                [&]() -> const RelocatedInstructionAddressOccurrence * {
              const RelocatedInstructionAddressOccurrence *Exact = nullptr;
              for (const RelocatedInstructionAddressOccurrence &Occurrence :
                   RelocatedInstructionAddressOccurrences) {
                if (!consumeEvidence())
                  return nullptr;
                if (!Occurrence.DefinesOutput || Occurrence.OutputMayDepend ||
                    Occurrence.InstructionAddr != Def.Addr ||
                    Occurrence.OpSeq != Def.Seq ||
                    Occurrence.OutputOpcode != Def.Opcode ||
                    Occurrence.OutputWitness != Def.Output ||
                    Occurrence.TargetVA !=
                        (Value & resolverWidthMask(EvalSize)) ||
                    Occurrence.TargetOwnerVA == InvalidVA ||
                    !isExactAddressProvenance(Occurrence.Provenance))
                  continue;
                if (!consumeRelocatedOwnerQuery())
                  return nullptr;
                if (!CurrentImg->relocatedTargetBelongsToOwner(
                        Occurrence.TargetVA, Occurrence.TargetOwnerVA,
                        ExecutableCodeOwners))
                  continue;
                if (Exact)
                  return nullptr;
                Exact = &Occurrence;
              }
              return Exact;
            };
            const RelocatedInstructionAddressOccurrence *ExactAddressOutput =
                ExactAddressOutputOccurrence();
            const bool I386ModelZero =
                Def.Opcode == NdOp::INT_ADD && CurrentImg->Arch == Arch::X86 &&
                (Value & resolverWidthMask(EvalSize)) == 0 &&
                I386Model != nullptr;
            if (ExactAddressOutput) {
              Provenance = ExactAddressOutput->Provenance;
              Owner = ExactAddressOutput->TargetOwnerVA;
            } else if (I386ModelZero && ((LeftAddress && RightScalar) ||
                                         (RightAddress && LeftScalar))) {
              // ET_REL i386 models _GLOBAL_OFFSET_TABLE_ at zero.  The exact
              // GOTPC relocation occurrence proves this cancellation; a
              // numerically identical address+scalar expression without that
              // relocation must remain an address fragment after relinking.
              Provenance = ConstantAddressProvenance::Scalar;
              Owner = InvalidVA;
            } else if (Def.Opcode == NdOp::INT_ADD && LeftAddress &&
                       RightScalar) {
              Provenance = Left.Value->Provenance;
              Owner = Left.Value->AddressOwnerVA;
            } else if (Def.Opcode == NdOp::INT_ADD && RightAddress &&
                       LeftScalar) {
              Provenance = Right.Value->Provenance;
              Owner = Right.Value->AddressOwnerVA;
            } else if (Def.Opcode == NdOp::INT_SUB && LeftAddress &&
                       RightScalar) {
              Provenance = Left.Value->Provenance;
              Owner = Left.Value->AddressOwnerVA;
            } else if (Def.Opcode == NdOp::INT_ADD &&
                       ((LeftFragment && RightScalar) ||
                        (RightFragment && LeftScalar))) {
              // AArch64 ADRP materializes a page address fragment; the paired
              // scalar low-12 ADD at this exact CFG occurrence completes the
              // runtime address.  It has no object owner until the loader/table
              // role validates the resulting VA below.
              Provenance = ConstantAddressProvenance::Address;
            } else if (Def.Opcode == NdOp::INT_SUB && LeftFragment &&
                       RightScalar) {
              Provenance = ConstantAddressProvenance::Address;
            } else if (Def.Opcode == NdOp::INT_ADD && LeftAddress &&
                       RightFragment &&
                       OwnerContains(Value & resolverWidthMask(EvalSize),
                                     Right.Value->AddressOwnerVA)) {
              // ARM R_ARM_REL32 literal + the exact architectural PC completes
              // the relocation symbol's address.  The fragment owner, not the
              // coincident numeric value, authenticates the result.
              Provenance =
                  ExactOwnerProvenance(Value & resolverWidthMask(EvalSize));
              Owner = Right.Value->AddressOwnerVA;
            } else if (Def.Opcode == NdOp::INT_ADD && RightAddress &&
                       LeftFragment &&
                       OwnerContains(Value & resolverWidthMask(EvalSize),
                                     Left.Value->AddressOwnerVA)) {
              Provenance =
                  ExactOwnerProvenance(Value & resolverWidthMask(EvalSize));
              Owner = Left.Value->AddressOwnerVA;
            } else if (LeftAddress || RightAddress) {
              // Address+address, scalar-address, or an address combined with an
              // untyped immediate is not an exact address occurrence.
              Provenance = ConstantAddressProvenance::AddressFragment;
            }
            std::optional<ResolverScalarModelOrigin> ScalarModelOrigin;
            if (I386ModelZero &&
                Provenance == ConstantAddressProvenance::Scalar)
              ScalarModelOrigin = ResolverScalarModelOrigin{
                  I386Model->Model, I386Model->FieldVA,
                  I386Model->InstructionAddr, I386Model->OpSeq,
                  I386Model->Width};
            Full = budgetedResolverConstant(Value, EvalSize, Provenance, Owner,
                                            consumeEvidence,
                                            std::move(ScalarModelOrigin));
          }
        }
      } else if (((ActiveValueQuery &&
                   ActiveValueQuery->FoldScalarConstantOps) ||
                  NumbersAreAddresses) &&
                 (Def.Opcode == NdOp::INT_AND || Def.Opcode == NdOp::INT_OR ||
                  Def.Opcode == NdOp::INT_LEFT) &&
                 Def.NumInputs >= 2 && Def.Output.Size != 0 &&
                 Def.Output.Size <= sizeof(uint64_t)) {
        // Materialized scalar masks often span several instructions (for
        // example, two immediate halves joined by a shift and OR), and so
        // does the address of a table in an image that is not moved. Prove
        // their exact value at the queried use instead of trusting a linear
        // prefix fold that cannot account for alternate control-flow paths.
        ResolverResult Left = applyNumericOperandRole(
            Def, 0, resolveOperand(Block, I, Def.Inputs[0], Depth + 1));
        ResolverResult Right = applyNumericOperandRole(
            Def, 1, resolveOperand(Block, I, Def.Inputs[1], Depth + 1));
        auto Scalar = [&](const ResolverResult &Value) {
          return Value.Kind == ResolverResultKind::Value && Value.Value &&
                 Value.Value->K == ResolverValueExpr::Kind::Constant &&
                 Value.Value->Provenance == ConstantAddressProvenance::Scalar;
        };
        if (Scalar(Left) && Scalar(Right) &&
            Left.Value->Size == Def.Output.Size &&
            (Def.Opcode == NdOp::INT_LEFT ||
             Right.Value->Size == Def.Output.Size)) {
          const uint64_t Width = Def.Output.Size * 8;
          const uint64_t A = Left.Value->Constant;
          const uint64_t B = Right.Value->Constant;
          std::optional<uint64_t> Folded;
          if (Def.Opcode == NdOp::INT_AND)
            Folded = A & B;
          else if (Def.Opcode == NdOp::INT_OR)
            Folded = A | B;
          else if (B < Width)
            Folded = A << B;
          if (Folded)
            Full = budgetedResolverConstant(
                *Folded & resolverWidthMask(Def.Output.Size), Def.Output.Size,
                ConstantAddressProvenance::Scalar, InvalidVA, consumeEvidence);
        }
      } else if (Def.Opcode == NdOp::SELECT && Def.NumInputs >= 3) {
        ResolverResult TrueValue =
            resolveOperand(Block, I, Def.Inputs[1], Depth + 1);
        ResolverResult FalseValue =
            resolveOperand(Block, I, Def.Inputs[2], Depth + 1);
        const ResolverResult Condition =
            resolvePredicate(Block, I, Def.Inputs[0], Depth + 1);
        if (Condition.Kind == ResolverResultKind::Value && Condition.Value &&
            Condition.Value->K == ResolverValueExpr::Kind::Constant &&
            Condition.Value->Provenance == ConstantAddressProvenance::Scalar) {
          const auto &Chosen =
              Condition.Value->Constant ? TrueValue : FalseValue;
          if (Chosen.Kind == ResolverResultKind::Value && Chosen.Value &&
              Chosen.Value->Size == Def.Output.Size)
            Full = Chosen.Value;
        }
        TrueValue = constrainOnCondition(TrueValue, Condition, true);
        FalseValue = constrainOnCondition(FalseValue, Condition, false);
        if (!Full && TrueValue.Kind == ResolverResultKind::Value &&
            FalseValue.Kind == ResolverResultKind::Value) {
          ResolverRootKey MergeRoot;
          if (!makeResolverRootKey(MergeRoot, "Q",
                                   {Def.Addr, static_cast<uint64_t>(Def.Seq)},
                                   consumeEvidence, &EvidenceBudgetExhausted)) {
            Result = resolverInvalid();
            break;
          }
          if (!consumeEvidence(4)) {
            Result = resolverInvalid();
            break;
          }
          const std::array<ResolverResult, 2> MergeInputs = {TrueValue,
                                                             FalseValue};
          ResolverResult Merged = mergeResolverResults(
              MergeInputs, MergeRoot.view(),
              /*IgnoreTransparentCycles=*/false, GraphWorkBudget,
              consumeEvidence, &EvidenceBudgetExhausted);
          if (Merged.Kind == ResolverResultKind::Value)
            Full = Merged.Value;
          if (ResolvingPredicate && Full && Condition.Value &&
              Full->K == ResolverValueExpr::Kind::Merge && consumeEvidence(5)) {
            auto Chosen = std::make_shared<ResolverValueExpr>(*Full);
            Chosen->SelectCondition = Condition.Value;
            Full = std::move(Chosen);
          }
        }
      } else if (originalAArch64TableLoad(Def)) {
        // A register-offset LOAD keeps its address check in this form. Like a
        // LOAD with a computed address, it defines its own occurrence: its
        // index belongs to the address role, and may close a loop that later
        // uses of this value do not depend on.
        Full = namedResolverRoot(Def.Output.Size, "D",
                                 {Def.Addr, static_cast<uint64_t>(Def.Seq),
                                  static_cast<unsigned>(Def.Output.Space),
                                  Def.Output.Offset, Def.Output.Size});
      } else if (Def.Opcode == NdOp::LOAD && Def.NumInputs >= 1) {
        const NdVar &Address =
            Def.NumInputs >= 2 ? Def.Inputs[1] : Def.Inputs[0];
        // An exact store and reload in this block can agree without a
        // function-entry frame coordinate. Keep the first memory barrier and
        // prove that both operands use the same unchanged full guest pointer.
        auto localAddressCarrier =
            [&](NdVar Value, int Before,
                va_t Address) -> std::optional<std::pair<NdVar, int>> {
          for (unsigned N = 0; N < limits::kMaxQuasiCopyDepth; ++N) {
            if (!consumeEvidence())
              return std::nullopt;
            if (Value.isReg())
              return Value.Size == CurrentImg->getPointerSize()
                         ? std::optional(std::pair{Value, Before})
                         : std::nullopt;
            if (!Value.isTemp())
              return std::nullopt;
            int Writer = -1;
            for (int K = Before - 1; K >= 0 && B.Ops[K].Addr == Address; --K) {
              if (!consumeEvidence())
                return std::nullopt;
              const auto &Output = B.Ops[K].Output;
              if (Output.Space == Value.Space &&
                  Output.Offset == Value.Offset) {
                Writer = K;
                break;
              }
            }
            if (Writer < 0)
              return std::nullopt;
            const LowOp &Transport = B.Ops[Writer];
            const bool Copy = Transport.Opcode == NdOp::COPY &&
                              Transport.NumInputs == 1 &&
                              Transport.Output.Size == Value.Size &&
                              Transport.Inputs[0].Size == Value.Size;
            const bool Widen =
                Transport.Opcode == NdOp::INT_ZEXT &&
                Transport.NumInputs == 1 &&
                Transport.Output.Size == Value.Size &&
                Value.Size <= sizeof(va_t) &&
                Transport.Inputs[0].Size == CurrentImg->getPointerSize() &&
                Value.Size > Transport.Inputs[0].Size;
            if (!Copy && !Widen)
              return std::nullopt;
            Value = Transport.Inputs[0];
            Before = Writer;
          }
          return std::nullopt;
        };
        if (!ActiveFrameMemoryQuery && Def.Output.Size <= sizeof(uint64_t) &&
            Def.MemoryOrdering == NdMemoryOrdering::None &&
            Def.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
          for (int J = I - 1; J >= 0; --J) {
            if (!consumeEvidence())
              break;
            const LowOp &Writer = B.Ops[J];
            if (Writer.MemoryOrdering != NdMemoryOrdering::None ||
                Writer.Opcode == NdOp::CALL ||
                Writer.Opcode == NdOp::INDIR_CALL ||
                Writer.Opcode == NdOp::INTRINSIC ||
                Writer.Opcode == NdOp::ATOMIC_XCHG ||
                Writer.Opcode == NdOp::ATOMIC_ADD ||
                Writer.Opcode == NdOp::ATOMIC_CMPXCHG ||
                Writer.Opcode == NdOp::COND_BR ||
                Writer.Opcode == NdOp::BRANCH ||
                Writer.Opcode == NdOp::INDIR_BR ||
                Writer.Opcode == NdOp::RETURN)
              break;
            if (Writer.Opcode != NdOp::STORE)
              continue;
            const auto Memory = lowMemoryOperands(Writer);
            if (!Memory.Complete || !Memory.StoredValue->isConst() ||
                Memory.AccessSize != Def.Output.Size ||
                Writer.MemoryAddressSpace != NdMemoryAddressSpace::Default)
              break;
            const auto StoreGuard = instructionIsGuarded(Writer.Addr);
            if (!StoreGuard || *StoreGuard)
              break;
            const auto StoredAt =
                localAddressCarrier(*Memory.Address, J, Writer.Addr);
            const auto LoadedAt = localAddressCarrier(Address, I, Def.Addr);
            if (!StoredAt || !LoadedAt ||
                StoredAt->first.Space != LoadedAt->first.Space ||
                StoredAt->first.Offset != LoadedAt->first.Offset ||
                StoredAt->first.Size != LoadedAt->first.Size)
              break;
            const auto Carrier = viewOf(StoredAt->first);
            bool Unchanged = Carrier.Valid;
            for (int K = std::min(StoredAt->second, LoadedAt->second);
                 Unchanged && K < std::max(StoredAt->second, LoadedAt->second);
                 ++K) {
              if (!consumeEvidence()) {
                Unchanged = false;
                break;
              }
              if (sameContainer(Carrier, viewOf(B.Ops[K].Output)))
                Unchanged = false;
            }
            if (Unchanged)
              Full = constantValue(*Memory.StoredValue).Value;
            break;
          }
        }
        uint64_t SlotBase = InvalidVA;
        int64_t SlotOffset = 0;
        // Canonical frame addresses have their own point-sensitive proof.
        // Resolve that storage directly before expanding a generic address
        // expression: reconstructing an invariant FP through every CFG merge
        // also reconstructs unrelated loop predicates and can exhaust the
        // candidate's evidence budget before reaching its dominating spill.
        const bool HasFrameSlot =
            !Full && Def.MemoryOrdering == NdMemoryOrdering::None &&
            Def.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            canonicalFrameSlotKey(Block, I - 1, Address, SlotBase, SlotOffset);
        // Only literal recovery or an earlier compatible load needs the
        // generic address value. A barrier or the end of the search can rule
        // out reuse without expanding unrelated loop-carried address inputs.
        ResolverResult AddressValue = resolverInvalid();
        bool AddressResolved = false;
        auto resolveLoadAddress = [&] {
          if (!AddressResolved) {
            AddressResolved = true;
            AddressValue = resolveOperand(Block, I, Address, Depth + 1);
          }
          return AddressValue.Kind == ResolverResultKind::Value;
        };
        if (!Full && !HasFrameSlot && supportsLiteral(Def.Output.Size) &&
            Def.MemoryOrdering == NdMemoryOrdering::None &&
            Def.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
          resolveLoadAddress();
          if (AddressValue.Kind == ResolverResultKind::Value &&
              AddressValue.Value &&
              AddressValue.Value->K == ResolverValueExpr::Kind::Constant &&
              isExactAddressProvenance(AddressValue.Value->Provenance))
            Full = literalValue(AddressValue.Value->Constant, Def.Output.Size);
        }
        if (HasFrameSlot) {
          ResolverResult Loaded =
              resolveMemory(Block, I, SlotBase, SlotOffset, Def.Output.Size,
                            false, Depth + 1);
          // Preserve existing store/loop proofs before trying observations:
          // a later read must not replace a proved reaching writer with a
          // recursive dependency on itself.
          if (Loaded.Kind != ResolverResultKind::Value &&
              AllowFrameReadObservations)
            Loaded = resolveMemory(Block, I, SlotBase, SlotOffset,
                                   Def.Output.Size, true, Depth + 1);
          if (Loaded.Kind == ResolverResultKind::Value)
            Full = Loaded.Value;
        }
        if (!Full) {
          // A load of the address an earlier load read, of the same width and
          // with nothing between them that may write memory, reads the value
          // the earlier load read: `cmp dword [rcx], 6; ja default` bounds the
          // index `mov eax, [rcx]` loads next.  Only a straight path back
          // through single predecessors, stopping at a root of the graph, is
          // searched, so the earlier load runs before this one on every path.
          // A frame slot whose stores do not settle its value (an atomic,
          // call or unknown-alias barrier before them) is matched by its slot:
          // `cmp byte [rbp-0x38], 3; ja default` bounds the index
          // `movzx edx, byte [rbp-0x38]` reloads next.  Otherwise the LOAD
          // defines its own occurrence, which a later use of it may compare
          // but a distinct reload cannot borrow guard evidence from.
          const auto SameLoad = [&](const LowOp &Op) {
            return Op.Opcode == NdOp::LOAD && Op.NumInputs == Def.NumInputs &&
                   Op.Output.Size == Def.Output.Size &&
                   Op.MemoryAddressSpace == Def.MemoryAddressSpace;
          };
          // Two loads whose addresses carry the same register and
          // displacement, with no write of that register between them, read
          // the same address (detail::loadAddressCarrier).
          auto loadAddressCarrier = [&](const std::vector<LowOp> &Ops,
                                        int Before, va_t InsnAddr,
                                        NdVar Value) {
            return detail::loadAddressCarrier(
                Ops, Before, InsnAddr, Value, CurrentImg->getPointerSize(),
                [&] { return consumeEvidence(); });
          };
          const std::optional<std::pair<NdVar, uint64_t>> LoadCarrier =
              HasFrameSlot ? std::nullopt
                           : loadAddressCarrier(B.Ops, I, Def.Addr, Address);
          const LaneView CarrierView =
              LoadCarrier ? viewOf(LoadCarrier->first) : LaneView{};
          const bool CarrierUsable = LoadCarrier && CarrierView.Valid;
          if ((!AddressResolved ||
               AddressValue.Kind == ResolverResultKind::Value ||
               CarrierUsable) &&
              Def.MemoryOrdering == NdMemoryOrdering::None &&
              consumeEvidence(2)) {
            int SearchBlock = Block;
            int SearchEnd = I;
            std::set<int> Searched{Block};
            std::vector<std::pair<int, int>> CrossedEdges;
            bool Stop = false;
            bool CarrierWritten = false;
            for (uint32_t Hop = 0;
                 !Stop && Hop < limits::kMaxJumpTableReloadSearchBlocks;
                 ++Hop) {
              const ResolverFlowBlock &Searching = Graph.Blocks[SearchBlock];
              for (int J = SearchEnd - 1; J >= 0 && !Stop; --J) {
                const LowOp &Op = Searching.Ops[J];
                if (!consumeEvidence() || detail::mayWriteMemory(Op)) {
                  Stop = true;
                  break;
                }
                if (!SameLoad(Op)) {
                  if (CarrierUsable &&
                      sameContainer(CarrierView, viewOf(Op.Output)))
                    CarrierWritten = true;
                  continue;
                }
                const NdVar &EarlierAddress =
                    Op.NumInputs >= 2 ? Op.Inputs[1] : Op.Inputs[0];
                if (HasFrameSlot) {
                  uint64_t EarlierBase = InvalidVA;
                  int64_t EarlierOffset = 0;
                  if (!canonicalFrameSlotKey(SearchBlock, J - 1, EarlierAddress,
                                             EarlierBase, EarlierOffset) ||
                      EarlierBase != SlotBase || EarlierOffset != SlotOffset)
                    continue;
                } else if (const auto EarlierCarrier =
                               CarrierUsable && !CarrierWritten &&
                                       !sameContainer(CarrierView,
                                                      viewOf(Op.Output))
                                   ? loadAddressCarrier(Searching.Ops, J,
                                                        Op.Addr, EarlierAddress)
                                   : std::nullopt;
                           EarlierCarrier &&
                           EarlierCarrier->first.Space ==
                               LoadCarrier->first.Space &&
                           EarlierCarrier->first.Offset ==
                               LoadCarrier->first.Offset &&
                           EarlierCarrier->first.Size ==
                               LoadCarrier->first.Size &&
                           EarlierCarrier->second == LoadCarrier->second) {
                  // Same register and displacement, and neither this load
                  // nor anything after it wrote the register: the same
                  // address.
                } else {
                  if (CarrierUsable &&
                      sameContainer(CarrierView, viewOf(Op.Output)))
                    CarrierWritten = true;
                  if (!resolveLoadAddress()) {
                    // Only a same-register load further back can still
                    // match; a load writes no memory.
                    if (CarrierUsable)
                      continue;
                    Stop = true;
                    break;
                  }
                  const std::array<ResolverResult, 2> Addresses = {
                      AddressValue, resolveOperand(SearchBlock, J,
                                                   EarlierAddress, Depth + 1)};
                  if (Addresses[1].Kind != ResolverResultKind::Value ||
                      mergeResolverResults(Addresses, /*MergeRoot=*/{},
                                           /*IgnoreTransparentCycles=*/false,
                                           GraphWorkBudget, consumeEvidence,
                                           &EvidenceBudgetExhausted,
                                           /*CompareAddressArithmetic=*/true)
                              .Kind != ResolverResultKind::Value)
                    continue;
                }
                ResolverResult Earlier =
                    resolveValue(SearchBlock, J + 1, Op.Output, Depth + 1);
                for (auto Edge = CrossedEdges.rbegin();
                     Edge != CrossedEdges.rend(); ++Edge) {
                  if (!consumeEvidence(2)) {
                    Earlier = resolverInvalid();
                    break;
                  }
                  Earlier = constrainOnEdge(std::move(Earlier), Edge->first,
                                            Edge->second, Depth);
                }
                if (Earlier.Kind == ResolverResultKind::Value &&
                    Earlier.Value && Earlier.Value->Size == Def.Output.Size)
                  Full = Earlier.Value;
                Stop = true;
              }
              // A root of this pruned graph has entries outside it.
              if (Stop || Searching.Preds.size() != 1 ||
                  IsRootBlock[static_cast<size_t>(SearchBlock)])
                break;
              const int Previous = Searching.Preds.front();
              if (!ResolvingPredicate) {
                if (!consumeEvidence(6))
                  break;
                CrossedEdges.emplace_back(Previous, SearchBlock);
              }
              SearchBlock = Previous;
              if (SearchBlock < 0 ||
                  SearchBlock >= static_cast<int>(Graph.Blocks.size()) ||
                  !Searched.insert(SearchBlock).second)
                break;
              SearchEnd =
                  static_cast<int>(Graph.Blocks[SearchBlock].Ops.size());
            }
          }
          if (!Full)
            Full = namedResolverRoot(Def.Output.Size, "D",
                                     {Def.Addr, static_cast<uint64_t>(Def.Seq),
                                      static_cast<unsigned>(Def.Output.Space),
                                      Def.Output.Offset, Def.Output.Size});
        }
      }

      // An exact copy already forwarded a value-cycle token into Result.
      // Rebuilding it as a transform would name a new value and drop the
      // save/restore join.
      if (!Full && Result.Kind != ResolverResultKind::Cycle &&
          Def.NumInputs > 0) {
        // Preserve occurrence-level dependency even when this proof session
        // does not model the operation's value semantics.  Must-equality still
        // requires the exact same transform occurrence and input graph, while
        // MayDepend can see through an unmodelled ADD/SUB/shift/logic chain
        // instead of losing the edge behind an opaque output root.  Unknown
        // inputs receive occurrence-local roots, so this can conservatively
        // reject an incomplete domain but cannot manufacture a constant or
        // equate unrelated operations.
        std::vector<ResolverValue> Dependencies;
        if (consumeEvidenceProduct(Def.NumInputs, 2) && consumeEvidence(2)) {
          Dependencies.reserve(Def.NumInputs);
          for (int InputNo = 0; InputNo < Def.NumInputs; ++InputNo) {
            if (!consumeEvidence(2)) {
              Dependencies.clear();
              break;
            }
            ResolverResult Input = applyNumericOperandRole(
                Def, InputNo,
                resolveOperand(Block, I, Def.Inputs[InputNo], Depth + 1));
            if (Input.Kind == ResolverResultKind::Value && Input.Value) {
              Dependencies.push_back(Input.Value);
            } else {
              // A cycle closes an active walk whose other inputs are still
              // visited; it supplies no new unknown source. Pending-walk
              // ownership prevents reuse before that closure is complete.
              // An invalid input (for example a call clobber) has no such
              // dependency proof and must retain that failure through copies.
              const uint16_t InputSize = Def.Inputs[InputNo].Size != 0
                                             ? Def.Inputs[InputNo].Size
                                             : Def.Output.Size;
              ResolverValue Unknown =
                  namedResolverRoot(InputSize, "U",
                                    {Def.Addr, static_cast<uint64_t>(Def.Seq),
                                     static_cast<uint64_t>(InputNo)},
                                    Input.Kind == ResolverResultKind::Invalid);
              if (!Unknown) {
                Dependencies.clear();
                break;
              }
              Dependencies.push_back(std::move(Unknown));
            }
          }
        }
        if (EvidenceBudgetExhausted) {
          Result = resolverInvalid();
          break;
        }
        // Architectural division guards use byte-sized predicates. Fold
        // those exact scalar facts before a SELECT transports its arm; keep
        // other transforms on the ordinary symbolic path.
        if (Def.Output.Size == 1 && Dependencies.size() == 2 &&
            consumeEvidence(24)) {
          std::vector<std::optional<uint64_t>> Constants;
          std::vector<uint16_t> Sizes;
          for (const auto &Input : Dependencies) {
            Constants.push_back(Input->K == ResolverValueExpr::Kind::Constant &&
                                        Input->Provenance ==
                                            ConstantAddressProvenance::Scalar
                                    ? std::optional<uint64_t>(Input->Constant)
                                    : std::nullopt);
            Sizes.push_back(Input->Size);
          }
          if (const auto Folded = evaluateJumpTableGuardPartialPrimitive(
                  Def.Opcode, Def.Output.Size, Constants, Sizes))
            Full = budgetedResolverConstant(*Folded, Def.Output.Size,
                                            ConstantAddressProvenance::Scalar,
                                            InvalidVA, consumeEvidence);
        }
        if (!Full && !Dependencies.empty()) {
          // Scalar bit counts are in [0, input bits], including a zero input.
          // Keep the producer occurrence and dependencies, with its known-zero
          // high bytes represented by an explicit extension. This lets a byte
          // guard authenticate the full-width index without symbolically
          // expanding the count. Check declared operand widths, not fallback
          // roots: an opaque malformed input may have borrowed Output.Size.
          const bool ByteCount =
              (Def.Opcode == NdOp::POPCOUNT || Def.Opcode == NdOp::LZCOUNT) &&
              Def.NumInputs == 1 && Def.Inputs[0].Size != 0 &&
              Def.Inputs[0].Size <= sizeof(uint64_t) && Def.Output.Size > 1 &&
              Def.Output.Size <= sizeof(uint64_t);
          Full =
              namedResolverTransform(ByteCount ? 1 : Def.Output.Size, "T",
                                     {static_cast<unsigned>(Def.Opcode),
                                      Def.Addr, static_cast<uint64_t>(Def.Seq)},
                                     std::move(Dependencies), Def.Opcode);
          if (ByteCount)
            Full = resolverExtend(Full, Def.Output.Size, false, consumeEvidence,
                                  &EvidenceBudgetExhausted);
        }
      }
      if (!Full && Result.Kind != ResolverResultKind::Cycle)
        Full = namedResolverRoot(Def.Output.Size, "D",
                                 {Def.Addr, static_cast<uint64_t>(Def.Seq),
                                  static_cast<unsigned>(Def.Output.Space),
                                  Def.Output.Offset, Def.Output.Size});

      if (Full) {
        Result = PreserveExactGuestPointerLane
                     ? resolverValue(Full)
                     : projectDefinition(Full, Output, Query, ZeroWrite);
        if (Result.Kind != ResolverResultKind::Value && Overlaps &&
            !(OBegin <= QBegin && QEnd <= OEnd)) {
          // A partial-register definition creates a composite value: the
          // overlapping lane comes from this definition while every untouched
          // byte still comes from the value immediately before it.  Naming the
          // whole result as one opaque root loses the new lane's dependency;
          // e.g. `andb $1,%r10b` would make a later full-R10 table index look
          // unrelated to the mask and permit a relocation-run fallback.
          //
          // Keep the exact definition occurrence as a Transform over both
          // sources.  Must-equality consumers can still recognize two uses of
          // this same composite state, while MayDepend walks into the narrow
          // definition and therefore fails closed when the untouched wide
          // lane leaves the table domain incomplete.
          ResolverResult Old = resolveValue(Block, I, V, Depth + 1);
          std::vector<ResolverValue> Dependencies;
          if (!consumeEvidenceProduct(2, 2) || !consumeEvidence(2)) {
            Result = resolverInvalid();
            break;
          }
          Dependencies.reserve(2);
          if (Old.Kind == ResolverResultKind::Value && Old.Value) {
            if (!consumeEvidence()) {
              Result = resolverInvalid();
              break;
            }
            Dependencies.push_back(Old.Value);
          } else {
            ResolverValue OldRoot =
                namedResolverRoot(Query.Size, "POLD",
                                  {Def.Addr, static_cast<uint64_t>(Def.Seq),
                                   static_cast<unsigned>(Query.Space),
                                   Query.Container, Query.Begin, Query.Size},
                                  Old.Kind == ResolverResultKind::Invalid);
            if (!OldRoot || !consumeEvidence()) {
              Result = resolverInvalid();
              break;
            }
            Dependencies.push_back(std::move(OldRoot));
          }
          if (!consumeEvidence()) {
            Result = resolverInvalid();
            break;
          }
          Dependencies.push_back(Full);
          Result = resolverValue(
              namedResolverTransform(Query.Size, "PT",
                                     {Def.Addr, static_cast<uint64_t>(Def.Seq),
                                      Output.Begin, Output.Size},
                                     std::move(Dependencies)));
        }
      } else if (Result.Kind != ResolverResultKind::Cycle) {
        // A partial-register write does not expose the untouched bytes as one
        // reconstructible expression, but it does create a new, stable lane
        // state.  Name that state by the exact definition occurrence so uses
        // after the write agree with each other while no use before it can.
        Result = resolverValue(
            namedResolverRoot(Query.Size, "S",
                              {Def.Addr, static_cast<uint64_t>(Def.Seq),
                               static_cast<unsigned>(Query.Space),
                               Query.Container, Query.Begin, Query.Size},
                              /*Unresolved=*/true));
      }
      const std::optional<bool> Guarded = instructionIsGuarded(Def.Addr);
      if (!Guarded) {
        Result = resolverInvalid();
        break;
      }
      if (*Guarded) {
        ResolverResult Old = resolveValue(Block, I, V, Depth + 1);
        // Preserve both feasible values of a condition-executed definition.
        // Must-equality consumers below still require every arm to match, but
        // incomplete-domain checks can now ask whether *any* arm depends on a
        // predicated mask/offset producer.  Collapsing unequal arms to Invalid
        // erased exactly the unsafe path that the latter query must detect.
        ResolverRootKey MergeRoot;
        if (!makeResolverRootKey(MergeRoot, "G",
                                 {Def.Addr, static_cast<uint64_t>(Def.Seq)},
                                 consumeEvidence, &EvidenceBudgetExhausted) ||
            !consumeEvidence(4)) {
          Result = resolverInvalid();
          break;
        }
        const std::array<ResolverResult, 2> MergeInputs = {Old, Result};
        Result = mergeResolverResults(MergeInputs, MergeRoot.view(),
                                      /*IgnoreTransparentCycles=*/false,
                                      GraphWorkBudget, consumeEvidence,
                                      &EvidenceBudgetExhausted);
      }
      break;
    }

    if (!Found) {
      llvm::SmallVector<ResolverResult, 2> Incoming;
      if (B.Preds.size() == std::numeric_limits<size_t>::max() ||
          !consumeEvidenceProduct(B.Preds.size() + 1, 2) ||
          !consumeEvidence(2)) {
        ValueMemo.erase(MemoIt);
        ++ResolverMemoGeneration;
        return resolverInvalid();
      }
      Incoming.reserve(B.Preds.size() + 1);
      // Each disconnected CFG root has a distinct incoming register state.
      // The canonical function entry also retains its initial state when a
      // loop back-edge targets it.
      detail::ResolverValueSource Source{Block, false};
      if (GraphWorkBudget && V.isReg() && Depth > PassedBlockDepth)
        if (const auto Set = valueSource(Block, V, Query))
          Source = *Set;
      const bool MeetsHere =
          Source == detail::ResolverValueSource{Block, false};
      if (!MeetsHere)
        Incoming.push_back(resolveValue(
            Source.Block,
            Source.AtEnd
                ? static_cast<int>(Graph.Blocks[Source.Block].Ops.size())
                : 0,
            V, Depth + 1));
      if (MeetsHere && V.isReg() && IsRootBlock[Block]) {
        // Reads of two widths at one entry are parts of one register. Name the
        // whole register, so that a check of EDX bounds what a copy of RDX
        // carries on.
        const LaneView Lane = viewOf(V);
        const bool Part = Lane.Valid && Lane.Size < Lane.ContainerSize &&
                          Lane.ContainerSize <= sizeof(uint64_t);
        const uint16_t RootSize = Part ? Lane.ContainerSize : V.Size;
        ResolverValue EntryRoot = namedResolverRoot(
            RootSize, "L",
            {B.Start, Part ? Lane.Container : V.Offset, RootSize});
        if (Part && EntryRoot)
          EntryRoot =
              resolverSlice(EntryRoot, Lane.Begin, V.Size, consumeEvidence,
                            &QueryResolverAnalysisIncomplete);
        // A linked PIC procedure is entered with its address in t9.
        // Require the actual entry, including when only its low word is used.
        if (CurrentImg && B.Start == CurrentFuncEntry &&
            V.Offset == mipsreg::T9 &&
            (!Part || (!Lane.Begin &&
                       hasMIPS32BitAddressIn64BitGPR(CurrentImg->Arch))) &&
            V.Size == CurrentImg->getPointerSize() &&
            mips::hasClassicProcedureMode(*CurrentImg) &&
            CurrentImg->MIPS->PICGP &&
            !CurrentImg->functionHasBytePatch(CurrentFuncEntry))
          EntryRoot = budgetedResolverConstant(
              B.Start, V.Size, ConstantAddressProvenance::Address, InvalidVA,
              consumeEvidence);
        if (!EntryRoot || !consumeEvidence()) {
          Incoming.clear();
        } else {
          Incoming.push_back(resolverValue(std::move(EntryRoot)));
        }
      }
      for (int Pred :
           MeetsHere ? llvm::ArrayRef<int>(B.Preds) : llvm::ArrayRef<int>()) {
        if (!consumeEvidence(2)) {
          Incoming.clear();
          break;
        }
        const ResolverFlowBlock &PredBlock = Graph.Blocks[Pred];
        ResolverResult IncomingValue = resolveValue(
            Pred, static_cast<int>(PredBlock.Ops.size()), V, Depth + 1);

        IncomingValue =
            constrainOnEdge(std::move(IncomingValue), Pred, Block, Depth);
        if (EvidenceBudgetExhausted) {
          Incoming.clear();
          break;
        }
        // A cycle of this lane is transparent below.  A cycle of another
        // lane is the value an exact copy saved in this register.  The
        // restore reads it back, so the carried token has to survive the
        // block boundary.  It is not this lane's own value.
        Incoming.push_back(std::move(IncomingValue));
      }
      if (Incoming.empty()) {
        Result = resolverInvalid();
      } else {
        const ResolverResult *CarriedToken = nullptr;
        bool CarriedConflict = false;
        bool CarriedDisagrees = false;
        for (const ResolverResult &Arm : Incoming) {
          if (Arm.Kind == ResolverResultKind::Cycle && Arm.HasCycleLane &&
              !sameCycleLane(Arm, V)) {
            if (!CarriedToken)
              CarriedToken = &Arm;
            else if (CarriedToken->CycleSpace != Arm.CycleSpace ||
                     CarriedToken->CycleOffset != Arm.CycleOffset ||
                     CarriedToken->CycleSize != Arm.CycleSize)
              CarriedConflict = true;
            continue;
          }
          if (Arm.Kind == ResolverResultKind::Cycle)
            continue;
          CarriedDisagrees = true;
        }
        if (CarriedToken) {
          // Charge the same arm walk the value merge would have charged.
          // A concrete value, an invalid arm, or two different tokens does
          // not agree with the saved value.  Same-lane and untagged cycles
          // add none.
          if (Incoming.size() > (std::numeric_limits<size_t>::max() - 2) / 2)
            consumeEvidence(std::numeric_limits<size_t>::max());
          if (EvidenceBudgetExhausted || CarriedConflict || CarriedDisagrees ||
              !consumeEvidence(Incoming.size() * 2 + 2))
            Result = resolverInvalid();
          else
            Result = *CarriedToken;
        } else {
          ResolverRootKey MergeRoot;
          Result =
              makeResolverRootKey(MergeRoot, "PB",
                                  {B.Start, static_cast<unsigned>(Query.Space),
                                   Query.Container, Query.Begin},
                                  consumeEvidence, &EvidenceBudgetExhausted,
                                  /*Materialize=*/Incoming.size() > 1)
                  ? mergeResolverResults(
                        Incoming, MergeRoot.view(),
                        /*IgnoreTransparentCycles=*/true, GraphWorkBudget,
                        consumeEvidence, &EvidenceBudgetExhausted,
                        /*CompareAddressArithmetic=*/false,
                        ActiveValueQuery && ActiveValueQuery->Relation ==
                                                JumpTableValueRelation::
                                                    JoinedUnsignedFeasibleSet)
                  : resolverInvalid();
        }
      }
    }

    if (Result.Kind != ResolverResultKind::Cycle)
      ++ResolverMemoGeneration;
    // A nested save/restore loop closes the saved register's own cycle.
    // When its only remaining input is one live outer register, carry that
    // lane back to the outer loop. Only whole-lane copies propagate a tagged
    // cycle; a computed update, memory walk or competing input cannot do so.
    const bool ClosesCopy =
        !ResolvingTaint && sameCycleLane(Result, V) && V.isReg() &&
        V.Size == TRI.PointerSize &&
        Walks.Frames.back().Dependencies.LastIdentity == Walk.Self.LastIdentity;
    const auto Pending = Walk.finish();
    if (ClosesCopy && !Pending.empty() && Pending.First == Pending.Last &&
        !Walks.closesThroughComputation(Pending)) {
      const NdVar *Outer = Walks.Frames[Pending.First].Lane;
      if (Outer && Outer->isReg() && Outer->Size == V.Size)
        Result = resolverCycle(Outer);
    }
    MemoIt->second.Walk = {Result, ResolverMemoGeneration, Pending};
    return Result;
  };

  // All queries below share the same CFG snapshot and reaching-value/memory
  // memo tables.  This avoids rebuilding the whole proof graph for every
  // candidate/anchor pair in a large dispatch DAG.  One global work budget is
  // deliberately shared across the batch; exhaustion fails remaining queries
  // closed rather than turning attacker-controlled graph size into unbounded
  // analysis work.
  size_t MatchBudget = InitialMatchBudget;
  bool MatchBudgetExhausted = false;
  bool SymbolBudgetExhausted = false;
  auto consumeMatchWork = [&](size_t Amount = 1) {
    if (Amount > MatchBudget) {
      MatchBudget = 0;
      MatchBudgetExhausted = true;
      Complete = false;
      return false;
    }
    if (!consumeEvidence(Amount)) {
      MatchBudget = 0;
      MatchBudgetExhausted = true;
      return false;
    }
    MatchBudget -= Amount;
    return true;
  };
  std::function<bool(const ResolverValue &, const ResolverValue &, unsigned)>
      sameResolverValueBudgeted = [&](const ResolverValue &A,
                                      const ResolverValue &B, unsigned Depth) {
        if (Depth > MaxResolverDepth) {
          MatchBudgetExhausted = true;
          Complete = false;
          return false;
        }
        if (!consumeMatchWork())
          return false;
        if (A == B)
          return true;
        if (!A || !B || A->K != B->K || A->Size != B->Size ||
            A->SliceOffset != B->SliceOffset || A->Constant != B->Constant ||
            A->Provenance != B->Provenance ||
            A->AddressOwnerVA != B->AddressOwnerVA ||
            A->Root.size() != B->Root.size())
          return false;
        if (!budgetedResolverRootsEqual(A->Root, B->Root, consumeMatchWork) ||
            A->Opcode != B->Opcode || A->HasOpcode != B->HasOpcode ||
            A->ConstraintKind != B->ConstraintKind ||
            A->ScalarModelOrigin != B->ScalarModelOrigin ||
            A->Inputs.size() != B->Inputs.size())
          return false;
        if (!sameResolverValueBudgeted(A->Input, B->Input, Depth + 1))
          return false;
        for (size_t I = 0; I < A->Inputs.size(); ++I)
          if (!sameResolverValueBudgeted(A->Inputs[I], B->Inputs[I], Depth + 1))
            return false;
        return true;
      };
  auto sameAllowedValue = [&](const ResolverValue &Value,
                              const ResolverValue &Allowed,
                              bool RequireExactAddressOwner) {
    if (sameResolverValueBudgeted(Value, Allowed, /*Depth=*/0))
      return true;
    if (MatchBudgetExhausted)
      return false;
    if (!Value || !Allowed || Value->K != ResolverValueExpr::Kind::Constant ||
        Allowed->K != ResolverValueExpr::Kind::Constant ||
        Value->Size != Allowed->Size || Value->Constant != Allowed->Constant)
      return false;
    if (NumbersAreAddresses && !Value->ScalarModelOrigin &&
        !Allowed->ScalarModelOrigin)
      return true;
    if (!isExactAddressProvenance(Value->Provenance) ||
        !isExactAddressProvenance(Allowed->Provenance))
      return false;
    // A generic exact-address anchor intentionally has no object owner.  When
    // both sides do carry loader-authenticated owners they must agree.
    if (RequireExactAddressOwner)
      return Value->AddressOwnerVA == Allowed->AddressOwnerVA;
    return Value->AddressOwnerVA == InvalidVA ||
           Allowed->AddressOwnerVA == InvalidVA ||
           Value->AddressOwnerVA == Allowed->AddressOwnerVA;
  };

  // resolveValue names a register entering a CFG root block
  // "L:<block>:<register offset>:<width>".  Two such roots of one block whose
  // registers share a container and start at the same byte are two reads of
  // one register: their common low bytes are equal.
  auto entryRootsShareLowBytes = [&](const ResolverValue &A,
                                     const ResolverValue &B) {
    auto fields = [](std::string_view Root, std::array<uint64_t, 3> &Out) {
      if (!Root.starts_with("L:"))
        return false;
      const char *Next = Root.data() + 2;
      const char *const End = Root.data() + Root.size();
      for (size_t I = 0; I < Out.size(); ++I) {
        if (I != 0) {
          if (Next == End || *Next != ':')
            return false;
          ++Next;
        }
        const auto Parsed = std::from_chars(Next, End, Out[I]);
        if (Parsed.ec != std::errc{})
          return false;
        Next = Parsed.ptr;
      }
      return Next == End;
    };
    if (!A || !B || A->K != ResolverValueExpr::Kind::Root ||
        B->K != ResolverValueExpr::Kind::Root ||
        !consumeMatchWork(A->Root.size() + B->Root.size()))
      return false;
    std::array<uint64_t, 3> AFields{}, BFields{};
    if (!fields(A->Root, AFields) || !fields(B->Root, BFields) ||
        AFields[0] != BFields[0] || AFields[2] != A->Size ||
        BFields[2] != B->Size)
      return false;
    const LaneView AView = viewOf(NdVar::reg(AFields[1], A->Size));
    const LaneView BView = viewOf(NdVar::reg(BFields[1], B->Size));
    return sameContainer(AView, BView) && AView.Begin == BView.Begin;
  };
  // Whether A and B have equal low N bytes.  A low slice keeps the low bytes
  // of its input, and so does an extension of an input at least N bytes wide,
  // so both are seen through first.
  auto sameLowBytes = [&](const ResolverValue &A, const ResolverValue &B,
                          uint16_t N, bool RequireExactAddressOwner) {
    auto source = [&](ResolverValue Value) {
      while (Value && Value->Input && Value->Input->Size >= N &&
             ((Value->K == ResolverValueExpr::Kind::Slice &&
               Value->SliceOffset == 0) ||
              Value->K == ResolverValueExpr::Kind::ZeroExtend ||
              Value->K == ResolverValueExpr::Kind::SignExtend)) {
        if (!consumeMatchWork())
          return ResolverValue{};
        Value = Value->Input;
      }
      return Value;
    };
    const ResolverValue SA = source(A);
    const ResolverValue SB = source(B);
    if (!SA || !SB || SA->Size < N || SB->Size < N)
      return false;
    if ((SA->Size == SB->Size &&
         sameAllowedValue(SA, SB, RequireExactAddressOwner)) ||
        entryRootsShareLowBytes(SA, SB))
      return true;
    auto lowBytes = [&](const ResolverValue &Value) {
      return Value->Size == N ? Value
                              : resolverSlice(Value, 0, N, consumeMatchWork,
                                              &MatchBudgetExhausted);
    };
    const ResolverValue LA = lowBytes(SA);
    const ResolverValue LB = lowBytes(SB);
    return LA && LB && sameAllowedValue(LA, LB, RequireExactAddressOwner);
  };
  // A mask that fits in N bytes clears every bit above them, so `x & c` is the
  // zero extension of the N-byte `x' & c`, where x' has x's low N bytes.
  // Compilers compare a narrow masked register and index with the wider mask
  // of the same register: libc++abi's readEncodedPointer has
  // `and w8,w1,#0xf; cmp w8,#0xc` before `and x8,x1,#0xf` on AArch64, and
  // `andb $0xf,%al; cmpb $0xc,%al` before `movzbl %sil,%eax; andl $0xf,%eax`
  // on x86-64.  The same lane is also compared raw and indexed after a mask
  // that keeps every bit of it: `cmp w0,#N` before `and x2,x0,#0xffffffff`.
  // A mask that drops bits inside the lane (`and x2,x0,#0xff`) is a different
  // value, and a raw W compare does not bound the high half of a live X
  // index.  Sign extension does not commute this way, so only zero extension
  // may use it; a zero extension of the wider mask keeps its value.
  auto maskedLaneZeroExtends = [&](const ResolverValue &Narrow,
                                   const ResolverValue &Wide,
                                   bool RequireExactAddressOwner) {
    auto maskOf = [](const ResolverValue &Value,
                     ResolverValue &Masked) -> std::optional<uint64_t> {
      if (!Value || Value->K != ResolverValueExpr::Kind::Transform ||
          !Value->HasOpcode || Value->Opcode != NdOp::INT_AND ||
          Value->Inputs.size() != 2)
        return std::nullopt;
      for (size_t I = 0; I < 2; ++I) {
        const ResolverValue &Mask = Value->Inputs[I];
        const ResolverValue &Other = Value->Inputs[1 - I];
        if (!Mask || Mask->K != ResolverValueExpr::Kind::Constant || !Other ||
            Other->K == ResolverValueExpr::Kind::Constant ||
            Other->Size != Value->Size)
          continue;
        // A constant narrower than the operation is zero-extended to it.
        // Numeric bitwise immediates use that rule (SymExec::fit); a set top
        // bit is still the zero-extended mask, not a sign extension.  An
        // explicit sign extension is its own value, not a narrow AND immediate.
        if (Mask->Size == 0 || Mask->Size > Value->Size)
          return std::nullopt;
        Masked = Other;
        return Mask->Constant & resolverWidthMask(Mask->Size);
      }
      return std::nullopt;
    };
    if (!Narrow || !Wide || Narrow->Size > Wide->Size || !consumeMatchWork(4))
      return false;
    ResolverValue WideAnd = Wide;
    while (WideAnd && WideAnd->K == ResolverValueExpr::Kind::ZeroExtend &&
           WideAnd->Input && WideAnd->Input->Size >= Narrow->Size) {
      if (!consumeMatchWork())
        return false;
      WideAnd = WideAnd->Input;
    }
    ResolverValue NarrowInput, WideInput;
    const std::optional<uint64_t> NarrowMask = maskOf(Narrow, NarrowInput);
    const std::optional<uint64_t> WideMask = maskOf(WideAnd, WideInput);
    if (NarrowMask && WideMask && *NarrowMask == *WideMask &&
        (*WideMask & ~resolverWidthMask(Narrow->Size)) == 0 &&
        sameLowBytes(NarrowInput, WideInput, Narrow->Size,
                     RequireExactAddressOwner))
      return true;
    // The compared value is the raw lane.  The index keeps every bit of that
    // lane and clears every bit above it, so the index is the lane's zero
    // extension.  Both-sides masking stays with the rule above.
    // A full-width address index is also proved by comparing the masked
    // register with its own low lane (`x2` against the 4-byte view of `x2`).
    // That lane is a zero-offset slice of this same AND.  Unwrapping the
    // slice yields the AND, which is not its input, so the low-byte walk
    // below cannot see the identity.  The mask itself proves it: every bit
    // above the slice is clear, so the AND is the slice's zero extension.
    // The field may be narrower than the slice.  `ubfx xD` then `cmp wD`
    // compares that slice of `(src >> lsb) & mask`; bits above the slice are
    // already clear, so the W compare bounds the X index.  A mask with any
    // bit above the slice is a wider value, and a zero mask is not a field.
    // Comparing the raw lane and then masking it remains the rule below.
    const uint64_t Lane = resolverWidthMask(Narrow->Size);
    auto sameTransformOccurrence = [&](const ResolverValue &A,
                                       const ResolverValue &B) {
      if (!A || !B)
        return false;
      if (A == B)
        return true;
      return A->K == ResolverValueExpr::Kind::Transform &&
             B->K == ResolverValueExpr::Kind::Transform && A->HasOpcode &&
             B->HasOpcode && A->Opcode == B->Opcode && A->Size == B->Size &&
             A->Root.size() >= 2 && A->Root.starts_with("T:") &&
             A->Root.size() == B->Root.size() &&
             budgetedResolverRootsEqual(A->Root, B->Root, consumeMatchWork);
    };
    const bool OwnLowLane = !NarrowMask && WideMask && *WideMask != 0 &&
                            (*WideMask & ~Lane) == 0 &&
                            Narrow->K == ResolverValueExpr::Kind::Slice &&
                            Narrow->SliceOffset == 0 && Narrow->Input &&
                            sameTransformOccurrence(Narrow->Input, WideAnd);
    const bool LaneMatch =
        OwnLowLane || (!NarrowMask && WideMask && *WideMask == Lane &&
                       sameLowBytes(Narrow, WideInput, Narrow->Size,
                                    RequireExactAddressOwner));
    return LaneMatch;
  };
  // `ubfx wD, wS, #lsb, #width` and a later `ubfx xD, xS, #lsb, #width` are
  // the same field.  The load wants a 64-bit index, so the compiler extracts
  // it again after the compare; both writes share one architectural register,
  // and the second kills the value the compare read.  Each extract is
  // `(src >> lsb) & mask`.  They are equal when the shift and mask match, the
  // field lies inside the narrower extract, and the sources share that lane.
  // Following either extract back to the whole source would treat a bound on
  // the field as a bound on every other bit.  A signed shift is a different
  // operation, and a mask or shift that differs is a different field.
  auto sameUnsignedBitfieldExtract = [&](const ResolverValue &First,
                                         const ResolverValue &Second,
                                         bool RequireExactAddressOwner) {
    struct Field {
      ResolverValue Source;
      uint16_t Size = 0;
      uint64_t Shift = 0;
      uint64_t Mask = 0;
      uint64_t Span = 0;
    };
    auto numeric = [](const ResolverValue &Value) -> std::optional<uint64_t> {
      if (!Value || Value->K != ResolverValueExpr::Kind::Constant ||
          Value->Size == 0 || Value->Size > sizeof(uint64_t) ||
          (Value->Provenance != ConstantAddressProvenance::Scalar &&
           Value->Provenance != ConstantAddressProvenance::Unknown))
        return std::nullopt;
      return Value->Constant & resolverWidthMask(Value->Size);
    };
    auto parse = [&](ResolverValue Value) -> std::optional<Field> {
      for (int Peel = 0; Peel < 4; ++Peel) {
        if (!Value || !consumeMatchWork())
          return std::nullopt;
        if (Value->K != ResolverValueExpr::Kind::ZeroExtend || !Value->Input ||
            Value->Input->Size == 0 || Value->Input->Size > Value->Size)
          break;
        Value = Value->Input;
      }
      if (!Value || Value->K != ResolverValueExpr::Kind::Transform ||
          !Value->HasOpcode || Value->Opcode != NdOp::INT_AND ||
          Value->Inputs.size() != 2 || Value->Size == 0 || !consumeMatchWork())
        return std::nullopt;
      const ResolverValue *Shifted = nullptr;
      std::optional<uint64_t> Mask;
      for (int Side = 0; Side < 2; ++Side) {
        const std::optional<uint64_t> Bits = numeric(Value->Inputs[Side]);
        if (!Bits)
          continue;
        Shifted = &Value->Inputs[1 - Side];
        Mask = Bits;
      }
      if (!Shifted || !*Shifted || !Mask || *Mask == 0 || !consumeMatchWork())
        return std::nullopt;
      const ResolverValue &Sh = *Shifted;
      if (Sh->K != ResolverValueExpr::Kind::Transform || !Sh->HasOpcode ||
          Sh->Opcode != NdOp::INT_RIGHT || Sh->Inputs.size() != 2)
        return std::nullopt;
      const std::optional<uint64_t> Shift = numeric(Sh->Inputs[1]);
      const ResolverValue &Src = Sh->Inputs[0];
      if (!Shift || *Shift >= 64 || !Src ||
          Src->K == ResolverValueExpr::Kind::Constant)
        return std::nullopt;
      uint64_t Span = 0;
      for (uint64_t Bits = *Mask; Bits != 0; Bits >>= 1)
        ++Span;
      if (Span == 0 || Span > 64 - *Shift)
        return std::nullopt;
      return Field{Src, Value->Size, *Shift, *Mask, Span};
    };
    const std::optional<Field> Left = parse(First);
    const std::optional<Field> Right = parse(Second);
    if (!Left || !Right || Left->Shift != Right->Shift ||
        Left->Mask != Right->Mask || Left->Span != Right->Span)
      return false;
    const Field &Narrow = Left->Size <= Right->Size ? *Left : *Right;
    const uint64_t NarrowBits = uint64_t(Narrow.Size) * 8u;
    if (Narrow.Shift + Narrow.Span > NarrowBits)
      return false;
    if ((Narrow.Mask & ~resolverWidthMask(Narrow.Size)) != 0)
      return false;
    return sameLowBytes(Left->Source, Right->Source, Narrow.Size,
                        RequireExactAddressOwner);
  };

  // Exact modulo-recipe queries are attacker-shaped proposals collected from
  // one function.  Share one symbolization budget across their entire batch;
  // giving every proposal a fresh full allowance would restore a
  // proposal-count-times-expression-size work multiplier even without SAT.
  size_t ExactModuloRecipeWork =
      limits::kMaxJumpTableModuloRecipeSymbolEvidenceWork;
  auto provesUnsignedUpperBound = [&](const ResolverValue &Value,
                                      uint64_t Bound, bool &ProofComplete,
                                      bool ExactModuloRecipeOnly = false,
                                      JumpTableFeasibleSet *FeasibleMask =
                                          nullptr,
                                      bool RetainGuards = false) {
    ProofComplete = false;
    const bool RetainPathPredicates = FeasibleMask || RetainGuards;
    const uint16_t MaximumSize =
        ExactModuloRecipeOnly ? 2 * sizeof(uint64_t) : sizeof(uint64_t);
    if (!Value || Value->Size == 0 || Value->Size > MaximumSize || Bound == 0 ||
        (FeasibleMask && Bound > JumpTableFeasibleSet::Capacity))
      return false;

    const uint32_t Width = uint32_t(Value->Size) * 8u;
    if (!ExactModuloRecipeOnly && !FeasibleMask && Width < 64 &&
        Bound >= (uint64_t{1} << Width)) {
      ProofComplete = true;
      return true;
    }

    symbolic::SymContext Ctx;
    size_t LocalWork =
        FeasibleMask
            ? std::min<size_t>(
                  limits::kMaxJumpTableFiniteSetSymbolEvidenceWork,
                  FiniteSetSymbolEvidenceBudgetForTesting.value_or(
                      limits::kMaxJumpTableFiniteSetSymbolEvidenceWork))
            : limits::kMaxJumpTableBoundSymbolEvidenceWork;
    size_t &Work = ExactModuloRecipeOnly ? ExactModuloRecipeWork : LocalWork;
    struct SymbolicValue {
      symbolic::SymRef Value;
      symbolic::SymRef Predicate;
    };
    std::map<const ResolverValueExpr *, SymbolicValue> Memo;
    std::map<std::pair<std::string, uint32_t>, symbolic::SymRef> Variables;
    std::map<std::pair<std::string, size_t>, symbolic::SymRef> MergeSelectors;
    std::vector<symbolic::SymRef> *ActivePathConstraints = nullptr;
    size_t MaxVariableKeyWork = 0;
    size_t MaxMergeSelectorKeyWork = 0;
    bool Exhausted = false;
    auto consumeSymbolWork = [&](size_t Amount = 1) {
      if (Amount > Work) {
        Work = 0;
        Exhausted = true;
        SymbolBudgetExhausted = true;
        return false;
      }
      if (!consumeEvidence(Amount)) {
        Work = 0;
        Exhausted = true;
        SymbolBudgetExhausted = true;
        return false;
      }
      Work -= Amount;
      return true;
    };
    auto consumeSymbolProduct = [&](size_t Count, size_t Cost) {
      if (Count != 0 && Cost > std::numeric_limits<size_t>::max() / Count)
        return consumeSymbolWork(std::numeric_limits<size_t>::max());
      return consumeSymbolWork(Count * Cost);
    };
    auto consumeSymbolSum = [&](std::initializer_list<size_t> Terms) -> bool {
      size_t Total = 0;
      for (size_t Term : Terms) {
        if (Term > std::numeric_limits<size_t>::max() - Total)
          return consumeSymbolWork(std::numeric_limits<size_t>::max());
        Total += Term;
      }
      return consumeSymbolWork(Total);
    };
    auto stringKeyWork = [&](const std::string &Name) -> std::optional<size_t> {
      if (Name.size() > std::numeric_limits<size_t>::max() - 2) {
        consumeSymbolWork(std::numeric_limits<size_t>::max());
        return std::nullopt;
      }
      return Name.size() + 2;
    };
    auto consumeDynamicMapLookup = [&](size_t KeyWork, size_t MaxKeyWork,
                                       size_t Count) {
      return consumeSymbolProduct(std::max(KeyWork, MaxKeyWork),
                                  orderedSetLookupWork(Count));
    };
    auto consumeDynamicMapInsert = [&](size_t KeyWork, size_t MaxKeyWork,
                                       size_t Count) {
      return consumeDynamicMapLookup(KeyWork, MaxKeyWork, Count) &&
             consumeSymbolProduct(KeyWork, 2) && consumeSymbolSum({size_t{3}});
    };
    auto unknownNamed = [&](const std::string &Name,
                            uint32_t Width) -> symbolic::SymRef {
      const std::optional<size_t> KeyWork = stringKeyWork(Name);
      if (!KeyWork || !consumeSymbolProduct(*KeyWork, 2))
        return {};
      auto Key = std::make_pair(Name, Width);
      if (!consumeDynamicMapLookup(*KeyWork, MaxVariableKeyWork,
                                   Variables.size()))
        return {};
      auto It = Variables.find(Key);
      if (It == Variables.end()) {
        // The context node is distinct from the ordered map's repeated
        // lookup, retained dynamic key/mapped value, node, and cleanup.
        if (!consumeSymbolWork() ||
            !consumeDynamicMapInsert(*KeyWork, MaxVariableKeyWork,
                                     Variables.size()))
          return {};
        const uint32_t KeyWidth = Key.second;
        It = Variables
                 .emplace(std::move(Key), Ctx.mkFreshVar(KeyWidth, "jt_value"))
                 .first;
        MaxVariableKeyWork = std::max(MaxVariableKeyWork, *KeyWork);
      }
      return It->second;
    };
    auto unknown = [&](const ResolverValue &Node) -> symbolic::SymRef {
      if (!Node->Root.empty())
        return unknownNamed(Node->Root, uint32_t(Node->Size) * 8u);
      UsedPointerSymbol = true;
      constexpr size_t OpaqueNameWork = 32;
      // Pay both the local dynamic string construction and its eventual
      // cleanup before the first allocation.  unknownNamed independently
      // owns the temporary/retained map-key lifetimes.
      if (!consumeSymbolProduct(OpaqueNameWork, 2))
        return {};
      const std::string Name =
          "opaque:" + std::to_string(reinterpret_cast<uintptr_t>(Node.get()));
      return unknownNamed(Name, uint32_t(Node->Size) * 8u);
    };

    auto appendPathConstraint = [&](symbolic::SymRef Predicate) {
      if (!Predicate || !ActivePathConstraints)
        return true;
      const size_t OldSize = ActivePathConstraints->size();
      if (OldSize == ActivePathConstraints->capacity()) {
        const size_t OldCapacity = ActivePathConstraints->capacity();
        const size_t NewCapacity = OldCapacity == 0 ? 1 : OldCapacity * 2;
        if (NewCapacity < OldCapacity ||
            NewCapacity > ActivePathConstraints->max_size() ||
            !consumeSymbolProduct(NewCapacity, 2) ||
            !consumeSymbolWork(OldSize))
          return false;
        ActivePathConstraints->reserve(NewCapacity);
      }
      if (!consumeSymbolWork())
        return false;
      ActivePathConstraints->push_back(Predicate);
      return true;
    };
    auto combinePathConstraints =
        [&](const std::vector<symbolic::SymRef> &Constraints) {
          if (Constraints.empty())
            return symbolic::SymRef{};
          if (Constraints.size() == 1)
            return Constraints.front();
          if (!consumeSymbolWork(Constraints.size()) || !consumeSymbolWork())
            return symbolic::SymRef{};
          return Ctx.mkAnd(Constraints);
        };

    std::function<symbolic::SymRef(const ResolverValue &, unsigned)> Symbolize;
    auto buildSymbolic = [&](const ResolverValue &Node,
                             unsigned Depth) -> symbolic::SymRef {
      if (!Node || Node->Size == 0) {
        Exhausted = true;
        SymbolBudgetExhausted = true;
        return {};
      }
      if (Node->Size > MaximumSize) {
        // Finite-set symbolization may encounter an unsupported wide value
        // below a later narrow slice/mask.  Returning no child lets that
        // enclosing narrow expression fall back to a fresh unconstrained
        // value, which is a safe over-approximation; invalid top-level values
        // and structural theorem queries remain incomplete.
        if (FeasibleMask && Depth != 0)
          return {};
        Exhausted = true;
        SymbolBudgetExhausted = true;
        return {};
      }
      if (Depth > MaxResolverDepth) {
        Exhausted = true;
        SymbolBudgetExhausted = true;
        return {};
      }
      if (!consumeSymbolWork())
        return {};
      if (Node->K == ResolverValueExpr::Kind::Constraint) {
        // On an equality-filtered arm the value itself is the compared
        // constant. Its input still remains in ResolverValue for provenance
        // and dependency queries; numerical range reasoning need not expand
        // an unrelated loop expression to rediscover that exact value.
        if (Node->ConstraintKind == ResolverConstraintKind::Equal) {
          if (!consumeSymbolWork())
            return {};
          return Ctx.mkConst(uint32_t(Node->Size) * 8u, Node->Constant);
        }
        if (Node->ConstraintKind == ResolverConstraintKind::None)
          return {};
        symbolic::SymRef Input = Symbolize(Node->Input, Depth + 1);
        if (!Input || Ctx.width(Input) != uint32_t(Node->Size) * 8u)
          return {};
        if (ActivePathConstraints) {
          if (!consumeSymbolWork(4))
            return {};
          symbolic::SymRef Constant =
              Ctx.mkConst(Ctx.width(Input), Node->Constant);
          symbolic::SymRef Predicate;
          switch (Node->ConstraintKind) {
          case ResolverConstraintKind::NotEqual:
            Predicate = Ctx.mkNot(Ctx.mkEq(Input, Constant));
            break;
          case ResolverConstraintKind::UnsignedLessThan:
            Predicate = Ctx.mkUlt(Input, Constant);
            break;
          case ResolverConstraintKind::UnsignedLessOrEqual:
            Predicate = Ctx.mkUle(Input, Constant);
            break;
          case ResolverConstraintKind::UnsignedGreaterThan:
            Predicate = Ctx.mkUlt(Constant, Input);
            break;
          case ResolverConstraintKind::UnsignedGreaterOrEqual:
            Predicate = Ctx.mkUle(Constant, Input);
            break;
          case ResolverConstraintKind::None:
          case ResolverConstraintKind::Equal:
            return {};
          }
          if (!appendPathConstraint(Predicate))
            return {};
        }
        // Cheap bounds deliberately omit reachability constraints. Finite
        // sets and explicit guarded bounds retain them for the authoritative
        // solver query; a constraint never grants storage or join authority.
        return Input;
      }
      const uint32_t NodeWidth = uint32_t(Node->Size) * 8u;
      symbolic::SymRef Result;
      switch (Node->K) {
      case ResolverValueExpr::Kind::Root:
      case ResolverValueExpr::Kind::UnresolvedRoot:
        Result = unknown(Node);
        break;
      case ResolverValueExpr::Kind::Constant:
        if (!consumeSymbolWork())
          break;
        // Exact modulo structure is an integer-domain certificate.  A
        // loader-authenticated address whose numeric bits happen to equal a
        // reciprocal, divisor, or shift literal is not scalar arithmetic.
        if (!ExactModuloRecipeOnly ||
            Node->Provenance == ConstantAddressProvenance::Scalar)
          Result = Ctx.mkConst(NodeWidth, Node->Constant);
        break;
      case ResolverValueExpr::Kind::Zero:
        if (!consumeSymbolWork())
          break;
        Result = Ctx.mkZero(NodeWidth);
        break;
      case ResolverValueExpr::Kind::ZeroExtend:
      case ResolverValueExpr::Kind::SignExtend: {
        symbolic::SymRef Input = Symbolize(Node->Input, Depth + 1);
        if (!Input || Ctx.width(Input) > NodeWidth)
          break;
        if (!consumeSymbolWork())
          break;
        Result = Node->K == ResolverValueExpr::Kind::ZeroExtend
                     ? Ctx.mkZExt(Input, NodeWidth)
                     : Ctx.mkSExt(Input, NodeWidth);
        break;
      }
      case ResolverValueExpr::Kind::Slice: {
        // A high-half product of two 64-bit values is lifted as a 128-bit
        // INT_MULT followed by SUBBYTES of the high half.  Exact
        // unsigned-modulo recipes need that high half as a 64-bit extract;
        // 16-byte nodes are otherwise rejected so SAT never sees a 128-bit
        // value.
        if (ExactModuloRecipeOnly && Node->Input && Node->Input->Size == 16 &&
            Node->SliceOffset + Node->Size <= 16 &&
            Node->Input->K == ResolverValueExpr::Kind::Transform &&
            Node->Input->HasOpcode && Node->Input->Opcode == NdOp::INT_MULT &&
            Node->Input->Inputs.size() == 2) {
          auto symbolizeMulhuOperand =
              [&](const ResolverValue &Wide) -> symbolic::SymRef {
            if (!Wide || Wide->Size != 16)
              return {};
            // Consecutive zexts collapse, so zext128(zext64(x32)) is stored
            // as zext128(x32).  Accept the 32- or 64-bit source and widen it
            // to 128 bits below.
            auto accept = [](uint16_t Size) { return Size == 4 || Size == 8; };
            if (Wide->K == ResolverValueExpr::Kind::ZeroExtend && Wide->Input &&
                accept(Wide->Input->Size))
              return Symbolize(Wide->Input, Depth + 1);
            if (Wide->K == ResolverValueExpr::Kind::Transform &&
                Wide->HasOpcode &&
                (Wide->Opcode == NdOp::INT_ZEXT ||
                 Wide->Opcode == NdOp::COPY) &&
                Wide->Inputs.size() == 1 && Wide->Inputs[0] &&
                accept(Wide->Inputs[0]->Size))
              return Symbolize(Wide->Inputs[0], Depth + 1);
            // A graph-growth replay can turn zext128(x) into a named merge
            // of zext128(x_i).  The low lane of that merge has the same
            // identity as the named narrow merge used by the back-subtract.
            // Every incoming arm must certify the same zero-extended width;
            // a mixed/sign-extended/opaque 128-bit merge cannot be narrowed.
            if (Depth < MaxResolverDepth &&
                Wide->K == ResolverValueExpr::Kind::Merge &&
                !Wide->Root.empty() && !Wide->Inputs.empty() &&
                consumeSymbolWork(Wide->Inputs.size())) {
              const ResolverValue &First = Wide->Inputs.front();
              if (!First || First->K != ResolverValueExpr::Kind::ZeroExtend ||
                  First->Size != 16 || !First->Input ||
                  !accept(First->Input->Size))
                return {};
              const uint16_t LowSize = First->Input->Size;
              if (!std::all_of(
                      Wide->Inputs.begin(), Wide->Inputs.end(),
                      [LowSize](const ResolverValue &Arm) {
                        return Arm &&
                               Arm->K == ResolverValueExpr::Kind::ZeroExtend &&
                               Arm->Size == 16 && Arm->Input &&
                               Arm->Input->Size == LowSize;
                      }))
                return {};
              return unknownNamed(Wide->Root, uint32_t(LowSize) * 8u);
            }
            return {};
          };
          if (symbolic::SymRef A =
                  symbolizeMulhuOperand(Node->Input->Inputs[0])) {
            symbolic::SymRef B = symbolizeMulhuOperand(Node->Input->Inputs[1]);
            const bool WidthOk = A && B &&
                                 (Ctx.width(A) == 32 || Ctx.width(A) == 64) &&
                                 (Ctx.width(B) == 32 || Ctx.width(B) == 64);
            if (WidthOk && consumeSymbolWork(8)) {
              symbolic::SymRef Prod =
                  Ctx.mkMul(Ctx.mkZExt(A, 128), Ctx.mkZExt(B, 128));
              Result = Ctx.mkExtract(Prod, uint32_t(Node->SliceOffset) * 8u,
                                     NodeWidth);
              break;
            }
          }
        }
        symbolic::SymRef Input = Symbolize(Node->Input, Depth + 1);
        const uint64_t Low = uint64_t(Node->SliceOffset) * 8u;
        if (!Input || Low > Ctx.width(Input) ||
            NodeWidth > Ctx.width(Input) - Low)
          break;
        if (!consumeSymbolWork())
          break;
        Result = Ctx.mkExtract(Input, static_cast<uint32_t>(Low), NodeWidth);
        break;
      }
      case ResolverValueExpr::Kind::Constraint:
        llvm_unreachable("path constraints are handled before memoization");
      case ResolverValueExpr::Kind::Merge: {
        if (Node->Inputs.empty())
          break;
        // Inspect a uniform extension before collapsing a named merge to an
        // arbitrary block-entry value.  The resolver can represent the same
        // predecessor lane once at its machine width and once after every arm
        // applies the same zext/sext.  Treating those named merges as unrelated
        // SymVar32/SymVar64 roots destroys the dividend identity of an exact
        // modulo recipe.  Hoisting preserves the real relation
        //   merge(ext(x_i)) == ext(merge(x_i))
        // without inspecting or constraining any predecessor value.
        if (!consumeSymbolWork(Node->Inputs.size()) || !Node->Inputs.front())
          break;
        const ResolverValueExpr::Kind FirstKind = Node->Inputs.front()->K;
        const bool HoistExtension =
            (FirstKind == ResolverValueExpr::Kind::ZeroExtend ||
             FirstKind == ResolverValueExpr::Kind::SignExtend) &&
            Node->Inputs.front()->Input &&
            std::all_of(Node->Inputs.begin(), Node->Inputs.end(),
                        [&](const ResolverValue &Arm) {
                          return Arm && Arm->K == FirstKind && Arm->Input &&
                                 Arm->Size == Node->Size &&
                                 Arm->Input->Size ==
                                     Node->Inputs.front()->Input->Size;
                        });
        std::optional<ResolverValueExpr::Kind> EnvelopeKind;
        uint16_t EnvelopeInputSize = 0;
        std::function<bool(const ResolverValue &, unsigned)>
            CollectUniformExtensionEnvelope = [&](const ResolverValue &Arm,
                                                  unsigned EnvelopeDepth) {
              if (!Arm || Arm->Size != Node->Size ||
                  EnvelopeDepth > MaxResolverDepth || !consumeSymbolWork())
                return false;
              if ((Arm->K == ResolverValueExpr::Kind::ZeroExtend ||
                   Arm->K == ResolverValueExpr::Kind::SignExtend) &&
                  Arm->Input && Arm->Input->Size < Arm->Size) {
                if (!EnvelopeKind) {
                  EnvelopeKind = Arm->K;
                  EnvelopeInputSize = Arm->Input->Size;
                  return true;
                }
                return *EnvelopeKind == Arm->K &&
                       EnvelopeInputSize == Arm->Input->Size;
              }
              if (Arm->K != ResolverValueExpr::Kind::Merge ||
                  Arm->Inputs.empty() || !consumeSymbolWork(Arm->Inputs.size()))
                return false;
              return std::all_of(Arm->Inputs.begin(), Arm->Inputs.end(),
                                 [&](const ResolverValue &Nested) {
                                   return CollectUniformExtensionEnvelope(
                                       Nested, EnvelopeDepth + 1);
                                 });
            };
        const bool ExactHoistExtension =
            ExactModuloRecipeOnly && !Node->Root.empty() &&
            std::all_of(Node->Inputs.begin(), Node->Inputs.end(),
                        [&](const ResolverValue &Arm) {
                          return CollectUniformExtensionEnvelope(Arm, 0);
                        }) &&
            EnvelopeKind.has_value();
        // An exact modulo-recipe theorem needs the algebra surrounding a CFG
        // value, not an expansion of every loop iteration that can feed it.
        // A named merge root identifies one block-entry lane in this immutable
        // graph snapshot.  Model that whole incoming value as one arbitrary
        // bit-vector: the quotient and back-subtract must still consume the
        // same root, while a sibling merge, local rewrite, or differently
        // named lane remains independent.  This also keeps final fixed-point
        // replay invariant under the addition of authenticated backedges.
        if (ExactModuloRecipeOnly && !Node->Root.empty()) {
          if (!ExactHoistExtension) {
            Result = unknown(Node);
            break;
          }
          symbolic::SymRef Input =
              unknownNamed(Node->Root, uint32_t(EnvelopeInputSize) * 8u);
          if (!Input || !consumeSymbolWork())
            break;
          Result = *EnvelopeKind == ResolverValueExpr::Kind::ZeroExtend
                       ? Ctx.mkZExt(Input, NodeWidth)
                       : Ctx.mkSExt(Input, NodeWidth);
          break;
        }
        auto SymbolizeArm = [&](const ResolverValue &Arm) {
          std::vector<symbolic::SymRef> ArmConstraints;
          llvm::SaveAndRestore<std::vector<symbolic::SymRef> *> ArmScope(
              ActivePathConstraints,
              RetainPathPredicates ? &ArmConstraints : nullptr);
          SymbolicValue Result;
          Result.Value =
              Symbolize(HoistExtension ? Arm->Input : Arm, Depth + 1);
          Result.Predicate = combinePathConstraints(ArmConstraints);
          return Result;
        };
        const SymbolicValue LastArm = SymbolizeArm(Node->Inputs.back());
        Result = LastArm.Value;
        symbolic::SymRef Reachable = LastArm.Predicate;
        for (size_t I = Node->Inputs.size() - 1; Result && I > 0; --I) {
          if (!consumeSymbolWork()) {
            Result = {};
            break;
          }
          const SymbolicValue Incoming = SymbolizeArm(Node->Inputs[I - 1]);
          symbolic::SymRef Arm = Incoming.Value;
          if (!Arm || Ctx.width(Arm) != Ctx.width(Result)) {
            Result = {};
            break;
          }
          // Repeated queries at different use points can reconstruct distinct
          // ResolverValueExpr objects for the same CFG predecessor join.  The
          // merge root names that join and lane; use one selector per arm so
          // the quotient and remainder retain their real path correlation.
          // Freshening every reconstruction treats one predecessor choice as
          // independent choices and makes a valid same-dividend modulo recipe
          // look unrelated.  An empty root is defensive-only and remains
          // pointer-local rather than correlating unrelated anonymous merges.
          std::string MergeRoot;
          if (!Node->Root.empty()) {
            const std::optional<size_t> RootWork = stringKeyWork(Node->Root);
            if (!RootWork || !consumeSymbolProduct(*RootWork, 2)) {
              Result = {};
              break;
            }
            MergeRoot = Node->Root;
          } else {
            UsedPointerSymbol = true;
            constexpr size_t AnonymousMergeNameWork = 32;
            if (!consumeSymbolProduct(AnonymousMergeNameWork, 2)) {
              Result = {};
              break;
            }
            MergeRoot = "anon:" +
                        std::to_string(reinterpret_cast<uintptr_t>(Node.get()));
          }
          const std::optional<size_t> KeyWork = stringKeyWork(MergeRoot);
          if (!KeyWork || !consumeSymbolProduct(*KeyWork, 2)) {
            Result = {};
            break;
          }
          auto Key = std::make_pair(std::move(MergeRoot), I - 1);
          if (!consumeDynamicMapLookup(*KeyWork, MaxMergeSelectorKeyWork,
                                       MergeSelectors.size())) {
            Result = {};
            break;
          }
          auto It = MergeSelectors.find(Key);
          if (It == MergeSelectors.end()) {
            // Prepay the context variable and the complete dynamic-key map
            // insertion before allocating either retained object.
            if (!consumeSymbolWork() ||
                !consumeDynamicMapInsert(*KeyWork, MaxMergeSelectorKeyWork,
                                         MergeSelectors.size())) {
              Result = {};
              break;
            }
            It = MergeSelectors
                     .emplace(std::move(Key), Ctx.mkFreshVar(1, "jt_merge"))
                     .first;
            MaxMergeSelectorKeyWork =
                std::max(MaxMergeSelectorKeyWork, *KeyWork);
          }
          if (!consumeSymbolWork()) {
            Result = {};
            break;
          }
          Result = Ctx.mkIte(It->second, Arm, Result);
          // Only the selected predecessor's constraints apply. Conjoining
          // every arm would let an unreachable sibling suppress valid values.
          if (Incoming.Predicate || Reachable) {
            if (!consumeSymbolWork(2)) {
              Result = {};
              break;
            }
            const symbolic::SymRef True = Ctx.mkConst(1, 1);
            Reachable = Ctx.mkIte(
                It->second, Incoming.Predicate ? Incoming.Predicate : True,
                Reachable ? Reachable : True);
          }
        }
        if (Result && !appendPathConstraint(Reachable))
          Result = {};
        // Extension distributes over a predecessor-select exactly.  The
        // resolver represents it arm-wise so each arm retains provenance;
        // canonicalize it back to zext/sext(merge) for bit-vector reasoning,
        // but only when every arm performs the same extension from the same
        // width.  Mixed or partially extended merges remain untouched.
        if (Result && HoistExtension) {
          if (!consumeSymbolWork()) {
            Result = {};
            break;
          }
          Result = FirstKind == ResolverValueExpr::Kind::ZeroExtend
                       ? Ctx.mkZExt(Result, NodeWidth)
                       : Ctx.mkSExt(Result, NodeWidth);
        }
        break;
      }
      case ResolverValueExpr::Kind::Transform: {
        if (!Node->HasOpcode) {
          // An unmodelled partial-lane or memory transform may produce any
          // value of its output width.  A fresh bit-vector is conservative:
          // it can only prevent a finite-domain proof, never manufacture one.
          Result = unknown(Node);
          break;
        }
        // Arm GIC: ICH_VTR_EL2.PREbits [28:26] is at most 6. This
        // excludes a zero shift in 7 - PREbits. Constrain just this
        // occurrence, not the containing register or a sibling merge arm.
        if (ActivePathConstraints && CurrentImg->Arch == Arch::AArch64 &&
            readsAArch64VirtualInterruptType(*Node)) {
          Result = unknown(Node);
          if (!Result || !consumeSymbolWork(3) ||
              !appendPathConstraint(
                  Ctx.mkUle(Ctx.mkExtract(Result, 26, 3), Ctx.mkConst(3, 6))))
            return {};
          break;
        }
        std::vector<symbolic::SymRef> Inputs;
        if (!consumeSymbolProduct(Node->Inputs.size(), 2) ||
            !consumeSymbolWork(2))
          break;
        Inputs.reserve(Node->Inputs.size());
        for (const ResolverValue &Input : Node->Inputs) {
          if (!consumeSymbolWork()) {
            Inputs.clear();
            break;
          }
          symbolic::SymRef Symbolic = Symbolize(Input, Depth + 1);
          if (!Symbolic) {
            Inputs.clear();
            break;
          }
          if (!consumeSymbolWork()) {
            Inputs.clear();
            break;
          }
          Inputs.push_back(Symbolic);
        }
        if (!Inputs.empty()) {
          const size_t InputCount = Node->Inputs.size();
          if (InputCount > (std::numeric_limits<size_t>::max() - 10) / 5 ||
              !consumeSymbolWork(InputCount * 5 + 10))
            break;
          std::optional<symbolic::SymRef> Operation =
              symbolizeJumpTableIntegerOperation(Ctx, Node->Opcode, Node->Size,
                                                 Inputs, ExactModuloRecipeOnly);
          if (Operation)
            Result = *Operation;
        }
        if (!Result)
          Result = unknown(Node);
        break;
      }
      }
      return Result;
    };
    Symbolize = [&](const ResolverValue &Node,
                    unsigned Depth) -> symbolic::SymRef {
      if (!Node || Depth > MaxResolverDepth)
        return buildSymbolic(Node, Depth);
      if (!consumeSymbolWork(orderedSetLookupWork(Memo.size())))
        return {};
      if (auto It = Memo.find(Node.get()); It != Memo.end())
        return appendPathConstraint(It->second.Predicate) ? It->second.Value
                                                          : symbolic::SymRef{};
      SymbolicValue Result;
      {
        std::vector<symbolic::SymRef> Constraints;
        llvm::SaveAndRestore<std::vector<symbolic::SymRef> *> ConstraintScope(
            ActivePathConstraints,
            RetainPathPredicates ? &Constraints : nullptr);
        Result.Value = buildSymbolic(Node, Depth);
        Result.Predicate = combinePathConstraints(Constraints);
      }
      if (!Result.Value || Exhausted)
        return {};
      const size_t Lookup = orderedSetLookupWork(Memo.size());
      if (Lookup > std::numeric_limits<size_t>::max() - 7 ||
          !consumeSymbolWork(Lookup + 7))
        return {};
      // The initial selector and each finite-domain query share this cache.
      // A cached numerical expression alone would silently drop constraints
      // from nested transforms on every subsequent use.
      Memo.try_emplace(Node.get(), Result);
      return appendPathConstraint(Result.Predicate) ? Result.Value
                                                    : symbolic::SymRef{};
    };

    auto makeSolverOptions = [] {
      solver::SolverOptions Options;
      Options.BuildModel = false;
      Options.Sat.MaxConflicts = limits::kMaxJumpTableGuardSolverConflicts;
      Options.Sat.MaxPropagations =
          limits::kMaxJumpTableGuardSolverPropagations;
      Options.Sat.MaxWatchVisits = limits::kMaxJumpTableGuardSolverWatchVisits;
      Options.Blast.MaxWidth = 64;
      Options.Blast.MaxGates = limits::kMaxJumpTableGuardSolverGates;
      return Options;
    };

    if (FeasibleMask) {
      enum class FeasibleProofOutcome : uint8_t {
        Proven,
        Counterexample,
        Incomplete,
      };
      JumpTableFeasibleSet Mask;
      // Symbolize the complete selector before proving any merge arm, then
      // freeze the original-node prefix.  Full reciprocal-division recipe
      // matching may intern theorem nodes; the fixed prefix prevents a failed
      // earlier arm from supplying evidence to a later arm while still
      // sharing one context and one symbolic-work account.
      symbolic::SymRef Selector = Symbolize(Value, 0);
      if (!Selector || Exhausted || Ctx.width(Selector) != Width ||
          Ctx.numNodes() > std::numeric_limits<uint32_t>::max())
        return false;
      const size_t SelectorExpressionNodeCount = Ctx.numNodes();
      size_t SolverQueries = 0;
      if (!consumeSymbolWork(2))
        return false;
      std::vector<ResolverValue> SyntheticValues;
      auto retainSyntheticValue = [&](ResolverValue Value) -> ResolverValue {
        if (!Value)
          return {};
        if (SyntheticValues.size() == SyntheticValues.capacity()) {
          const size_t OldSize = SyntheticValues.size();
          const size_t OldCapacity = SyntheticValues.capacity();
          size_t NewCapacity = OldCapacity == 0 ? 1 : OldCapacity * 2;
          if (NewCapacity < OldCapacity ||
              NewCapacity > SyntheticValues.max_size() ||
              !consumeSymbolProduct(NewCapacity, 2) ||
              !consumeSymbolWork(OldSize))
            return {};
          SyntheticValues.reserve(NewCapacity);
        }
        if (!consumeSymbolWork())
          return {};
        SyntheticValues.push_back(Value);
        return Value;
      };
      std::function<FeasibleProofOutcome(const ResolverValue &, unsigned)>
          ProveFeasible = [&](const ResolverValue &Node,
                              unsigned Depth) -> FeasibleProofOutcome {
        if (!Node || Depth > MaxResolverDepth) {
          Exhausted = true;
          SymbolBudgetExhausted = true;
          return FeasibleProofOutcome::Incomplete;
        }
        // Distribute a value transform over one predecessor merge at a time.
        // This keeps edge constraints attached to the exact incoming arm they
        // guard.  Treating the whole merge as one unconstrained ITE loses the
        // correlation between `state == 0` and the exiting edge, while
        // globally asserting the predicate would incorrectly constrain the
        // entry/other predecessor arms.  Multiple merge inputs are expanded
        // recursively under the same local and candidate-wide work accounts.
        if (Node->K == ResolverValueExpr::Kind::Transform &&
            !Node->Inputs.empty()) {
          if (!consumeSymbolWork(Node->Inputs.size()))
            return FeasibleProofOutcome::Incomplete;
          size_t MergeInput = Node->Inputs.size();
          for (size_t I = 0; I < Node->Inputs.size(); ++I) {
            const ResolverValue &Input = Node->Inputs[I];
            if (Input && Input->K == ResolverValueExpr::Kind::Merge) {
              if (!consumeSymbolWork(Input->Inputs.size()))
                return FeasibleProofOutcome::Incomplete;
              const bool HasConstrainedArm = std::any_of(
                  Input->Inputs.begin(), Input->Inputs.end(),
                  [](const ResolverValue &Arm) {
                    return Arm && Arm->K == ResolverValueExpr::Kind::Constraint;
                  });
              if (HasConstrainedArm) {
                MergeInput = I;
                break;
              }
            }
          }
          if (MergeInput != Node->Inputs.size()) {
            const ResolverValue &Merge = Node->Inputs[MergeInput];
            if (!Merge || Merge->Inputs.empty() ||
                !consumeSymbolWork(Merge->Inputs.size()))
              return FeasibleProofOutcome::Incomplete;
            for (const ResolverValue &Arm : Merge->Inputs) {
              if (!consumeSymbolWork())
                return FeasibleProofOutcome::Incomplete;
              ResolverValue Replacement = Arm;
              if (!consumeSymbolProduct(Node->Inputs.size(), 2) ||
                  !consumeSymbolWork(2))
                return FeasibleProofOutcome::Incomplete;
              std::vector<ResolverValue> Inputs;
              Inputs.reserve(Node->Inputs.size());
              for (size_t I = 0; I < Node->Inputs.size(); ++I) {
                if (!consumeSymbolWork())
                  return FeasibleProofOutcome::Incomplete;
                Inputs.push_back(I == MergeInput ? Replacement
                                                 : Node->Inputs[I]);
              }
              ResolverValue Distributed =
                  retainSyntheticValue(budgetedResolverTransform(
                      Node->Size, Node->Root, std::move(Inputs),
                      Node->HasOpcode ? std::optional<NdOp>(Node->Opcode)
                                      : std::nullopt,
                      consumeSymbolWork));
              if (!Distributed)
                return FeasibleProofOutcome::Incomplete;
              const FeasibleProofOutcome Outcome =
                  ProveFeasible(Distributed, Depth + 1);
              if (Outcome != FeasibleProofOutcome::Proven)
                return Outcome;
            }
            return FeasibleProofOutcome::Proven;
          }
        }
        // A merge denotes the nondeterministic union of its incoming values.
        // Prove each output arm in the same context and under the same local
        // allowance instead of bit-blasting one large selector ITE.  This is
        // exact for an output-layer merge, retains every late predecessor in
        // the required replay, and avoids granting any coordinate that an arm
        // cannot independently produce.
        if (Node->K == ResolverValueExpr::Kind::Merge) {
          if (Node->Inputs.empty() || !consumeSymbolWork(Node->Inputs.size()) ||
              !consumeSymbolWork())
            return FeasibleProofOutcome::Incomplete;
          for (const ResolverValue &Arm : Node->Inputs) {
            const FeasibleProofOutcome Outcome = ProveFeasible(Arm, Depth + 1);
            if (Outcome != FeasibleProofOutcome::Proven)
              return Outcome;
          }
          return FeasibleProofOutcome::Proven;
        }

        if (!consumeSymbolWork(2))
          return FeasibleProofOutcome::Incomplete;
        std::vector<symbolic::SymRef> PathConstraints;
        ActivePathConstraints = &PathConstraints;
        symbolic::SymRef Index = Symbolize(Node, Depth);
        ActivePathConstraints = nullptr;
        if (!Index || Exhausted || Ctx.width(Index) != Width)
          return FeasibleProofOutcome::Incomplete;
        symbolic::SymRef PathPredicate;
        if (!PathConstraints.empty()) {
          if (PathConstraints.size() == 1) {
            PathPredicate = PathConstraints.front();
          } else {
            if (!consumeSymbolWork(PathConstraints.size()) ||
                !consumeSymbolWork())
              return FeasibleProofOutcome::Incomplete;
            PathPredicate = Ctx.mkAnd(PathConstraints);
          }
        }
        if (PathPredicate) {
          if (const std::optional<llvm::APInt> ConstantPredicate =
                  Ctx.asConst(PathPredicate)) {
            if (ConstantPredicate->isZero())
              return FeasibleProofOutcome::Proven;
            PathPredicate = {};
          }
        }
        const std::optional<llvm::APInt> ConstantIndex = Ctx.asConst(Index);
        // Every solver call of the proof takes one unit of its shared ceiling
        // and also debits the local and candidate symbolic accounts.
        auto consumeSolverQuery = [&] {
          if (SolverQueries ==
                  ::neverd::limits::ir::
                      kJumpTableResolverSliceMaxFiniteSetSolverQueries ||
              !consumeSymbolWork(3))
            return false;
          ++SolverQueries;
          return true;
        };
        if (ConstantIndex) {
          if (PathPredicate) {
            if (!consumeSolverQuery())
              return FeasibleProofOutcome::Incomplete;
            const solver::SatResult ConstraintResult = solver::checkSat(
                Ctx, PathPredicate, nullptr, makeSolverOptions());
            if (ConstraintResult == solver::SatResult::Unsat)
              return FeasibleProofOutcome::Proven;
            if (ConstraintResult != solver::SatResult::Sat)
              return FeasibleProofOutcome::Incomplete;
          }
          if (ConstantIndex->getActiveBits() > 64 ||
              ConstantIndex->getZExtValue() >= Bound)
            return FeasibleProofOutcome::Counterexample;
          Mask.set(ConstantIndex->getZExtValue());
          return FeasibleProofOutcome::Proven;
        }
        bool RecipeIncomplete = false;
        symbolic::SymRef NormalizedRemainder;
        bool ExactRecipe =
            !PathPredicate && provesDirectUnsignedModuloRecipe(
                                  Ctx, Index, Bound, consumeSymbolWork,
                                  &RecipeIncomplete, &NormalizedRemainder);
        // Reciprocal and explicit-division remainder recipes canonicalize to
        // x - q*N, whose symbolic root is Add.  Do not spend the bounded
        // structural matcher on unrelated masks or arithmetic; those retain
        // the finite SAT path and its shared solver-query ceiling.
        // A normalized merge arm created after the selector snapshot also
        // takes that SAT path. The matcher only sees the original nodes.
        if (!PathPredicate && !ExactRecipe && !RecipeIncomplete &&
            NormalizedRemainder &&
            NormalizedRemainder.index() < SelectorExpressionNodeCount &&
            Ctx.op(NormalizedRemainder) == symbolic::SymOp::Add) {
          // Recipe matching is an auxiliary fast proof.  A non-modulo Add can
          // otherwise consume the complete finite-set allowance while trying
          // reciprocal candidates and prevent the authoritative SAT fallback
          // from running.  Cap only this search; every unit still debits the
          // same local and candidate-wide accounts, and a malformed recipe
          // continues to report RecipeIncomplete.  Reaching the auxiliary cap
          // merely means "no theorem found" and grants no coordinate.
          // A decomposed merge arm deliberately avoids one large ITE SAT
          // query, so retain the transaction's remaining allowance for its
          // exact recipe.  A direct expression has the bounded SAT fallback
          // below and may reserve half of the local allowance for it.
          size_t RecipeSearchWork =
              Depth == 0
                  ? std::min<size_t>(
                        Work,
                        limits::kMaxJumpTableModuloRecipeSymbolEvidenceWork / 2)
                  : Work;
          bool RecipeSearchCutoff = false;
          auto consumeRecipeSearchWork = [&](size_t Amount = 1) {
            if (Amount > RecipeSearchWork) {
              RecipeSearchWork = 0;
              RecipeSearchCutoff = true;
              return false;
            }
            if (!consumeSymbolWork(Amount))
              return false;
            RecipeSearchWork -= Amount;
            return true;
          };
          ExactRecipe = provesExactUnsignedModuloRecipe(
              Ctx, Index, Bound, consumeRecipeSearchWork, &RecipeIncomplete,
              SelectorExpressionNodeCount);
          if (RecipeSearchCutoff && !Exhausted)
            RecipeIncomplete = false;
        }
        if (ExactRecipe) {
          Mask.setPrefix(Bound);
          return FeasibleProofOutcome::Proven;
        }
        if (RecipeIncomplete)
          return FeasibleProofOutcome::Incomplete;
        // One incremental solver holds this arm's path predicate. Prove the
        // envelope under an assumption, then read one feasible coordinate per
        // call from a model and exclude it until no value is left. Members an
        // earlier arm proved cannot change the union, so they are excluded
        // first: each later call is one new member or the last. The calls
        // follow the members, not the proposed envelope.
        solver::SolverOptions ModelOptions = makeSolverOptions();
        ModelOptions.BuildModel = true;
        solver::BitVectorSolver Solver(Ctx, ModelOptions);
        if (PathPredicate && !Solver.assertTrue(PathPredicate))
          return FeasibleProofOutcome::Incomplete;
        const bool FullWidthEnvelope =
            Width < 64 && Bound >= (uint64_t{1} << Width);
        if (!FullWidthEnvelope) {
          if (!consumeSolverQuery() || !consumeSymbolWork(2))
            return FeasibleProofOutcome::Incomplete;
          const symbolic::SymRef Outside =
              Ctx.mkNot(Ctx.mkUlt(Index, Ctx.mkConst(Width, Bound)));
          const solver::SatResult Result =
              Solver.check(llvm::ArrayRef<symbolic::SymRef>(Outside));
          if (Result == solver::SatResult::Sat)
            return FeasibleProofOutcome::Counterexample;
          if (Result != solver::SatResult::Unsat)
            return FeasibleProofOutcome::Incomplete;
        }
        for (uint64_t Low = 0; Low < Bound; ++Low) {
          if (!Mask.test(Low))
            continue;
          uint64_t High = Low;
          while (High + 1 < Bound && Mask.test(High + 1))
            ++High;
          if (!consumeSymbolWork(4))
            return FeasibleProofOutcome::Incomplete;
          const symbolic::SymRef Known =
              Low == High
                  ? Ctx.mkEq(Index, Ctx.mkConst(Width, Low))
                  : Ctx.mkAnd(Ctx.mkUle(Ctx.mkConst(Width, Low), Index),
                              Ctx.mkUle(Index, Ctx.mkConst(Width, High)));
          if (!Solver.assertFalse(Known))
            return FeasibleProofOutcome::Incomplete;
          Low = High;
        }
        for (;;) {
          if (!consumeSolverQuery())
            return FeasibleProofOutcome::Incomplete;
          const solver::SatResult Result = Solver.check();
          if (Result == solver::SatResult::Unsat)
            return FeasibleProofOutcome::Proven;
          if (Result != solver::SatResult::Sat)
            return FeasibleProofOutcome::Incomplete;
          const llvm::APInt Member =
              Ctx.eval(Index, Solver.model().asVarValues(Ctx));
          // The envelope and the exclusions already rule out every other
          // answer; one would mean the model and the formula disagree.
          if (Member.getActiveBits() > 64 || Member.getZExtValue() >= Bound ||
              Mask.test(Member.getZExtValue()) || !consumeSymbolWork(2))
            return FeasibleProofOutcome::Incomplete;
          Mask.set(Member.getZExtValue());
          if (!Solver.assertDistinct(Index,
                                     Ctx.mkConst(Width, Member.getZExtValue())))
            return FeasibleProofOutcome::Incomplete;
        }
      };
      const FeasibleProofOutcome Outcome = ProveFeasible(Value, 0);
      if (Outcome == FeasibleProofOutcome::Incomplete)
        return false;
      ProofComplete = true;
      if (Outcome == FeasibleProofOutcome::Counterexample)
        return false;
      *FeasibleMask = Mask;
      return !Mask.none();
    }

    std::vector<symbolic::SymRef> PathConstraints;
    symbolic::SymRef Index;
    {
      llvm::SaveAndRestore<std::vector<symbolic::SymRef> *> ConstraintScope(
          ActivePathConstraints, RetainGuards ? &PathConstraints : nullptr);
      Index = Symbolize(Value, 0);
    }
    if (!Index || Exhausted || Ctx.width(Index) != Width) {
      if (ExactModuloRecipeOnly && !Exhausted)
        ProofComplete = true;
      return false;
    }
    if (!FeasibleMask &&
        provesExactUnsignedModuloRecipe(Ctx, Index, Bound, consumeSymbolWork,
                                        &Exhausted)) {
      ProofComplete = true;
      return true;
    }
    SymbolBudgetExhausted |= Exhausted;
    if (ExactModuloRecipeOnly) {
      // A fully symbolized expression that does not match an exact unsigned
      // modulo recipe is a completed negative structural result.  In
      // particular, do not ask SAT whether the unrelated expression merely
      // happens to fit below the proposed table capacity.
      ProofComplete = !Exhausted;
      return false;
    }
    const bool FullWidthEnvelope =
        Width < 64 && Bound >= (uint64_t{1} << Width);
    if (!FullWidthEnvelope) {
      if (!consumeSymbolWork(3))
        return false;
      symbolic::SymRef Counterexample =
          Ctx.mkNot(Ctx.mkUlt(Index, Ctx.mkConst(Width, Bound)));
      // A guarded bound retains the selected predecessor's reachability
      // predicates just like a finite-set proof, without enumerating or
      // publishing any coordinates. Ordinary cheap bounds remain unchanged.
      const auto Predicate = combinePathConstraints(PathConstraints);
      if (Exhausted)
        return false;
      if (Predicate) {
        if (!consumeSymbolWork(2))
          return false;
        Counterexample = Ctx.mkAnd(Predicate, Counterexample);
      }
      const solver::SatResult Result =
          solver::checkSat(Ctx, Counterexample, nullptr, makeSolverOptions());
      switch (Result) {
      case solver::SatResult::Unknown:
      case solver::SatResult::Invalid:
        return false;
      case solver::SatResult::Sat:
        ProofComplete = true;
        return false;
      case solver::SatResult::Unsat:
        break;
      }
    }
    if (!FeasibleMask) {
      ProofComplete = true;
      return true;
    }
    llvm_unreachable("finite-set proofs return before scalar-bound proofs");
  };

  for (size_t QueryIndex = 0; QueryIndex < Queries.size(); ++QueryIndex) {
    // These shared failures invalidate the whole transaction below. Further
    // queries cannot publish any result, so do not rebuild their value DAGs.
    // A query-local reconstruction failure is different: independent queries
    // may still complete after their incomplete memo entries are cleared.
    if (EvidenceBudgetExhausted || MatchBudgetExhausted ||
        SymbolBudgetExhausted)
      break;
    if (QueryResolverAnalysisIncomplete) {
      // A depth-limited query may have cached Invalid values while unwinding.
      // Those entries are not evidence about an independent query in the same
      // immutable batch.  Their allocation and destruction were already
      // charged to the shared candidate account; clear them before continuing
      // so the next query can build a complete result of its own.
      ValueMemo.clear();
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
      FrameMemo.clear();
      FrameStates.clear();
      PrivateFrameAuditMemo.clear();
      FrameAddressTaintMemo.clear();
      QueryResolverAnalysisIncomplete = false;
    }
    QueryResolverDepthExceeded = false;
    if (!consumeEvidence()) {
      markIncomplete(QueryIndex);
      continue;
    }
    const JumpTableValueQuery &Query = Queries[QueryIndex];
    ActiveValueQuery = &Query;
    ReachesActiveUse.clear();
    FixedResumeCode.reset();
    ActiveUseBlock = -1;
    const bool OccurrenceRootMode =
        Query.UseDefinedAlternativesAsOccurrenceRoots;
    if (OccurrenceRootMode && !prepareDefinedOccurrenceRoots()) {
      markIncomplete(QueryIndex);
      continue;
    }
    if (MemoOccurrenceRootMode &&
        *MemoOccurrenceRootMode != OccurrenceRootMode) {
      ValueMemo.clear();
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
    }
    MemoOccurrenceRootMode = OccurrenceRootMode;
    if (MemoPrivateFrameCallMode &&
        *MemoPrivateFrameCallMode != Query.AllowPrivateFrameMemoryAcrossCalls) {
      ValueMemo.clear();
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
    }
    MemoPrivateFrameCallMode = Query.AllowPrivateFrameMemoryAcrossCalls;
    if (MemoScalarConstantFoldMode &&
        *MemoScalarConstantFoldMode != Query.FoldScalarConstantOps) {
      ValueMemo.clear();
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
    }
    MemoScalarConstantFoldMode = Query.FoldScalarConstantOps;
    // Taint reaches memory only through a store, and a taint query's batch asks
    // about the stored values themselves, so looking through reads adds nothing
    // to its answer. It would only spell every load of a loop-carried cell as
    // that loop's whole merge, which spends the batch's shared match budget.
    AllowFrameReadObservations =
        Query.Relation != JumpTableValueRelation::AuthenticatedFrameMemory &&
        Query.Relation != JumpTableValueRelation::FrameMemoryMatches &&
        Query.Relation != JumpTableValueRelation::MayDepend;
    if (MemoFrameReadMode && *MemoFrameReadMode != AllowFrameReadObservations) {
      ValueMemo.clear();
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
    }
    MemoFrameReadMode = AllowFrameReadObservations;
    ResolvingTaint = Query.Relation == JumpTableValueRelation::MayDepend;
    if (MemoTaintMode && *MemoTaintMode != ResolvingTaint) {
      ValueMemo.clear();
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
    }
    MemoTaintMode = ResolvingTaint;
    if (Query.Relation == JumpTableValueRelation::ReadonlyUnsignedEnvelope) {
      // These facts also depend on immutable image contents. The ordinary
      // batch cache authenticates graph facts only, so retain no such result.
      UsedCurrentImageEvidence = true;
      if (!consumeProofPointLookup()) {
        markIncomplete(QueryIndex);
        continue;
      }
      const auto Point = Graph.findPoint({Query.UseAddr, Query.UseSeq});
      if (!Point || (UseGroupContext && GuardedGroupProofContext))
        continue;
      bool StateComplete = true;
      const auto Mask = detail::readonlyScalarEnvelope(
          Graph, *CurrentImg, CurrentFuncEntry, Query.Candidate, *Point,
          Query.UnsignedUpperBound, resolverConditionEdges, consumeEvidence,
          GraphWorkBudget, StateComplete);
      if (Mask && StateComplete) {
        Results[QueryIndex] = true;
        if (QueryUnsignedFeasibleMasks)
          (*QueryUnsignedFeasibleMasks)[QueryIndex] =
              JumpTableFeasibleSet::fromLowWord(*Mask);
      }
      if (!StateComplete)
        markIncomplete(QueryIndex);
      continue;
    }
    const bool JoinedFiniteSet =
        Query.Relation == JumpTableValueRelation::JoinedUnsignedFeasibleSet;
    const bool FiniteSet =
        JoinedFiniteSet ||
        Query.Relation == JumpTableValueRelation::UnsignedFeasibleSet;
    const auto EdgeConstraintMode = predicateMode(&Query);
    if (MemoEdgeConstraintMode &&
        *MemoEdgeConstraintMode != EdgeConstraintMode) {
      ValueMemo.clear();
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
    }
    MemoEdgeConstraintMode = EdgeConstraintMode;
    if (MemoTableEdges && *MemoTableEdges != Query.TableEdges) {
      ValueMemo.clear();
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
    }
    MemoTableEdges = &Query.TableEdges;
    if (Query.Candidate.Size == 0 ||
        (Query.Relation != JumpTableValueRelation::UnsignedLessThan &&
         Query.Relation != JumpTableValueRelation::GuardedUnsignedLessThan &&
         Query.Relation != JumpTableValueRelation::ResolvableValue &&
         !discoversConstant(Query.Relation) && !FiniteSet &&
         Query.Relation != JumpTableValueRelation::ExactUnsignedModuloRecipe &&
         Query.Relation != JumpTableValueRelation::AuthenticatedFrameMemory &&
         Query.Alternatives.empty()))
      continue;

    if (Query.Relation == JumpTableValueRelation::SameCanonicalFrameAddress) {
      if (Query.Alternatives.size() != 1 ||
          Query.Alternatives.front().DefinedAtPoint)
        continue;
      if (!consumeProofPointLookup() || !consumeProofPointLookup()) {
        markIncomplete(QueryIndex);
        continue;
      }
      auto CandidatePoint = Graph.findPoint({Query.UseAddr, Query.UseSeq});
      auto AlternativePoint = Graph.findPoint(
          {Query.Alternatives.front().Addr, Query.Alternatives.front().Seq});
      if (!CandidatePoint || !AlternativePoint)
        continue;
      uint64_t CandidateBase = InvalidVA;
      uint64_t AlternativeBase = InvalidVA;
      int64_t CandidateOffset = 0;
      int64_t AlternativeOffset = 0;
      const auto [CandidateBlock, CandidateOp] = *CandidatePoint;
      const auto [AlternativeBlock, AlternativeOp] = *AlternativePoint;
      const bool CandidateFrame = canonicalFrameSlotKey(
          CandidateBlock, CandidateOp - 1, Query.Candidate, CandidateBase,
          CandidateOffset);
      const bool AlternativeFrame = canonicalFrameSlotKey(
          AlternativeBlock, AlternativeOp - 1, Query.Alternatives.front().Value,
          AlternativeBase, AlternativeOffset);
      if (!CandidateFrame || !AlternativeFrame) {
        if (QueryResolverAnalysisIncomplete)
          markIncomplete(QueryIndex, QueryResolverDepthExceeded);
        continue;
      }
      const std::optional<int64_t> AdjustedCandidate = stackCheckedOffset(
          CandidateOffset, Query.FrameByteAddend, /*Subtract=*/false);
      const std::optional<int64_t> AdjustedAlternative = stackCheckedOffset(
          AlternativeOffset, Query.AlternativeFrameByteAddend,
          /*Subtract=*/false);
      Results[QueryIndex] = AdjustedCandidate && AdjustedAlternative &&
                            CandidateBase == AlternativeBase &&
                            *AdjustedCandidate == *AdjustedAlternative;
      if (EvidenceBudgetExhausted || QueryResolverAnalysisIncomplete)
        markIncomplete(QueryIndex, QueryResolverDepthExceeded);
      continue;
    }

    ResolverResult CandidateValue;
    std::optional<ValueKey> CandidateRetryKey;
    int CandidateRetryBlock = -1;
    int CandidateRetryBefore = -1;
    if (Query.Relation == JumpTableValueRelation::AuthenticatedFrameMemory ||
        Query.Relation == JumpTableValueRelation::FrameMemoryMatches) {
      if (Query.FrameMemorySize == 0)
        continue;
      if (!consumeProofPointLookup()) {
        markIncomplete(QueryIndex);
        continue;
      }
      auto CandidatePoint = Graph.findPoint({Query.UseAddr, Query.UseSeq});
      if (!CandidatePoint)
        continue;
      const auto [CandidateBlock, CandidateOp] = *CandidatePoint;
      auto AddressPoint = CandidatePoint;
      if (Query.FrameAddressUseAddr != InvalidVA &&
          Query.FrameAddressUseSeq >= 0) {
        if (!consumeProofPointLookup()) {
          markIncomplete(QueryIndex);
          continue;
        }
        AddressPoint = Graph.findPoint(
            {Query.FrameAddressUseAddr, Query.FrameAddressUseSeq});
        if (!AddressPoint)
          continue;
      }
      const auto [AddressBlock, AddressOp] = *AddressPoint;
      uint64_t SlotBase = InvalidVA;
      int64_t SlotOffset = 0;
      if (!canonicalFrameSlotKey(AddressBlock, AddressOp - 1, Query.Candidate,
                                 SlotBase, SlotOffset)) {
        if (QueryResolverAnalysisIncomplete)
          markIncomplete(QueryIndex, QueryResolverDepthExceeded);
        continue;
      }
      const std::optional<int64_t> AdjustedOffset = stackCheckedOffset(
          SlotOffset, Query.FrameByteAddend, /*Subtract=*/false);
      if (!AdjustedOffset)
        continue;
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
      ActiveFrameMemoryQuery =
          Query.Relation == JumpTableValueRelation::AuthenticatedFrameMemory
              ? &Query
              : nullptr;
      CandidateValue = resolveMemory(CandidateBlock, CandidateOp, SlotBase,
                                     *AdjustedOffset, Query.FrameMemorySize,
                                     /*ObserveReads=*/false,
                                     /*Depth=*/0);
      ActiveFrameMemoryQuery = nullptr;
      MemoryMemo.clear();
      ++ResolverMemoGeneration;
      if (Query.Relation == JumpTableValueRelation::AuthenticatedFrameMemory) {
        Results[QueryIndex] = CandidateValue.Kind == ResolverResultKind::Value;
        if (EvidenceBudgetExhausted || QueryResolverAnalysisIncomplete)
          markIncomplete(QueryIndex, QueryResolverDepthExceeded);
        continue;
      }
      if (Query.AlternativeFrameValueOffsets.size() !=
          Query.Alternatives.size())
        continue;
    } else if (Query.Candidate.isConst()) {
      if (discoversConstant(Query.Relation)) {
        if (!consumeProofPointLookup()) {
          markIncomplete(QueryIndex);
          continue;
        }
        if (!Graph.findPoint({Query.UseAddr, Query.UseSeq}))
          continue;
      }
      CandidateValue = constantValue(Query.Candidate);
    } else if (Query.Candidate.isReg() || Query.Candidate.isTemp()) {
      if (!consumeProofPointLookup()) {
        markIncomplete(QueryIndex);
        continue;
      }
      auto CandidatePoint = Graph.findPoint({Query.UseAddr, Query.UseSeq});
      if (!CandidatePoint)
        continue;
      auto [CandidateBlock, CandidateBefore] = *CandidatePoint;
      if (Query.Relation == JumpTableValueRelation::MustEqual) {
        CandidateRetryBlock = CandidateBlock;
        CandidateRetryBefore = CandidateBefore;
        CandidateRetryKey =
            ValueKey{CandidateBlock,
                     CandidateBefore,
                     static_cast<uint8_t>(Query.Candidate.Space),
                     Query.Candidate.Offset,
                     Query.Candidate.Size,
                     ResolvingPredicate,
                     AllowFrameReadObservations};
      }
      if (Query.Relation == JumpTableValueRelation::ExactUnsignedModuloRecipe) {
        // This relation is defined only for an exact output occurrence.  The
        // ordinary query convention resolves inputs immediately before the
        // named op; advance exactly one operation after verifying that the
        // point really defines the requested lane.
        if (CandidateBlock < 0 ||
            CandidateBlock >= static_cast<int>(Graph.Blocks.size()) ||
            CandidateBefore < 0 ||
            CandidateBefore >=
                static_cast<int>(Graph.Blocks[CandidateBlock].Ops.size()))
          continue;
        const LowOp &Definition =
            Graph.Blocks[CandidateBlock].Ops[CandidateBefore];
        if (Definition.Output.Space != Query.Candidate.Space ||
            Definition.Output.Offset != Query.Candidate.Offset ||
            Definition.Output.Size != Query.Candidate.Size ||
            Definition.Addr != Query.UseAddr || Definition.Seq != Query.UseSeq)
          continue;
        const std::optional<bool> Guarded =
            instructionIsGuarded(Definition.Addr);
        if (!Guarded) {
          markIncomplete(QueryIndex);
          continue;
        }
        if (*Guarded)
          continue;
        ++CandidateBefore;
      }
      CandidateValue =
          resolveValue(CandidateBlock, CandidateBefore, Query.Candidate,
                       /*Depth=*/0);
    } else {
      continue;
    }
    if (EvidenceBudgetExhausted || QueryResolverAnalysisIncomplete) {
      markIncomplete(QueryIndex, QueryResolverDepthExceeded);
      continue;
    }
    if (CandidateValue.Kind != ResolverResultKind::Value) {
      if (Query.Relation == JumpTableValueRelation::MayDepend ||
          Query.Relation == JumpTableValueRelation::UnsignedLessThan ||
          Query.Relation == JumpTableValueRelation::GuardedUnsignedLessThan ||
          Query.Relation == JumpTableValueRelation::ResolvableValue ||
          FiniteSet) {
        markIncomplete(QueryIndex);
      }
      continue;
    }
    if (Query.Relation == JumpTableValueRelation::ResolvableValue) {
      Results[QueryIndex] = true;
      continue;
    }

    if (Query.Relation == JumpTableValueRelation::ExactUnsignedModuloRecipe) {
      bool ProofComplete = false;
      Results[QueryIndex] = provesUnsignedUpperBound(
          CandidateValue.Value, Query.UnsignedUpperBound, ProofComplete,
          /*ExactModuloRecipeOnly=*/true);
      if (!ProofComplete) {
        markIncomplete(QueryIndex);
      }
      continue;
    }

    if (Query.Relation == JumpTableValueRelation::UnsignedLessThan ||
        Query.Relation == JumpTableValueRelation::GuardedUnsignedLessThan) {
      bool ProofComplete = false;
      Results[QueryIndex] = provesUnsignedUpperBound(
          CandidateValue.Value, Query.UnsignedUpperBound, ProofComplete,
          /*ExactModuloRecipeOnly=*/false, /*FeasibleMask=*/nullptr,
          /*RetainGuards=*/Query.Relation ==
              JumpTableValueRelation::GuardedUnsignedLessThan);
      if (!ProofComplete) {
        markIncomplete(QueryIndex);
      }
      continue;
    }

    if (FiniteSet) {
      // A predicate disjunction may create an anonymous value union even on
      // one straight-line path. It cannot grant joined-guard ownership over
      // an ordinary mask or a shared physical table.
      if (JoinedFiniteSet && !CandidateValue.Value->ContainsPredecessorMerge)
        continue;
      // Only a joined predecessor domain may prove the wider envelope.
      const uint64_t MaximumEnvelope =
          JoinedFiniteSet ? limits::kMaxJumpTableJoinedDomainValues
                          : limits::kMaxJumpTableFeasibleSetValues;
      if (Query.UnsignedUpperBound > MaximumEnvelope) {
        markIncomplete(QueryIndex);
        continue;
      }
      bool ProofComplete = false;
      JumpTableFeasibleSet FeasibleMask;
      Results[QueryIndex] = provesUnsignedUpperBound(
          CandidateValue.Value, Query.UnsignedUpperBound, ProofComplete,
          /*ExactModuloRecipeOnly=*/false, &FeasibleMask);
      if (QueryUnsignedFeasibleMasks)
        (*QueryUnsignedFeasibleMasks)[QueryIndex] = FeasibleMask;
      if (!ProofComplete)
        markIncomplete(QueryIndex);
      continue;
    }

    std::optional<uint64_t> DiscoveredConstant;
    std::vector<ResolverValue> AllowedValues;
    if (discoversConstant(Query.Relation)) {
      const bool IsAddress =
          Query.Relation == JumpTableValueRelation::ConstantAddress;
      if (!Query.Alternatives.empty() ||
          (IsAddress ? Query.Candidate.Size != CurrentImg->getPointerSize()
                     : Query.Candidate.Size > sizeof(uint64_t)) ||
          Query.AllowZeroExtension || Query.AllowSignExtension ||
          Query.UseDefinedAlternativesAsOccurrenceRoots)
        continue;
      // A merge can propose any one of its arms: the existing all-path
      // matcher below must then prove that every arm has that exact constant.
      // Following only the first arm avoids an independent graph search or
      // a candidate inventory whose size depends on lexical layout.
      ResolverValue Proposed = CandidateValue.Value;
      unsigned Depth = 0;
      while (Proposed && Proposed->K == ResolverValueExpr::Kind::Merge &&
             !Proposed->Inputs.empty()) {
        if (++Depth > MaxResolverDepth || !consumeMatchWork()) {
          markIncomplete(QueryIndex, true);
          Proposed.reset();
          break;
        }
        Proposed = Proposed->Inputs.front();
      }
      if (!Proposed || Proposed->K != ResolverValueExpr::Kind::Constant ||
          Proposed->Size != Query.Candidate.Size || Proposed->ScalarModelOrigin)
        continue;
      if (IsAddress
              ? !NumbersAreAddresses &&
                    !isExactAddressProvenance(Proposed->Provenance)
              : Proposed->AddressOwnerVA != InvalidVA ||
                    (Proposed->Provenance !=
                         ConstantAddressProvenance::Unknown &&
                     Proposed->Provenance != ConstantAddressProvenance::Scalar))
        continue;
      if (!consumeEvidence(3)) {
        markIncomplete(QueryIndex);
        continue;
      }
      DiscoveredConstant = Proposed->Constant;
      AllowedValues.push_back(
          IsAddress
              ? budgetedResolverConstant(*DiscoveredConstant, Proposed->Size,
                                         ConstantAddressProvenance::Address,
                                         InvalidVA, consumeEvidence)
              : Proposed);
    }
    if (!consumeEvidenceProduct(Query.Alternatives.size(), 2) ||
        !consumeEvidence(2)) {
      markIncomplete(QueryIndex);
      continue;
    }
    AllowedValues.reserve(Query.Alternatives.size());
    for (const JumpTableValueOccurrence &Anchor : Query.Alternatives) {
      if (!consumeEvidence())
        break;
      ResolverResult IndexValue;
      if (Anchor.Value.isConst()) {
        IndexValue = constantValue(Anchor.Value);
      } else if (Anchor.Value.isReg() || Anchor.Value.isTemp()) {
        if (!consumeProofPointLookup()) {
          markIncomplete(QueryIndex);
          break;
        }
        auto IndexPoint = Graph.findPoint({Anchor.Addr, Anchor.Seq});
        // Alternatives are a union of authenticated producers.  A producer
        // pruned from this candidate's proof graph cannot reach the queried
        // use and is therefore irrelevant; it must not poison every other
        // reachable alternative.  The candidate itself is still a must-value
        // over every feasible predecessor below, so dropping an unreachable
        // anchor cannot turn an ambiguous path into a match.
        if (!IndexPoint)
          continue;
        auto [IndexBlock, IndexBefore] = *IndexPoint;
        if (Anchor.DefinedAtPoint)
          ++IndexBefore;
        IndexValue = resolveValue(IndexBlock, IndexBefore, Anchor.Value,
                                  /*Depth=*/0);
      }
      if (IndexValue.Kind != ResolverResultKind::Value) {
        if (Query.Relation == JumpTableValueRelation::MayDepend) {
          markIncomplete(QueryIndex);
        }
        continue;
      }
      if (Query.Relation == JumpTableValueRelation::MayDepend &&
          IndexValue.Value && IndexValue.Value->ContainsUnresolvedDependencies)
        markIncomplete(QueryIndex);
      if (Query.Relation == JumpTableValueRelation::FrameMemoryMatches) {
        const size_t AlternativeIndex =
            static_cast<size_t>(&Anchor - Query.Alternatives.data());
        const uint16_t SliceOffset =
            Query.AlternativeFrameValueOffsets[AlternativeIndex];
        if (!IndexValue.Value || SliceOffset > IndexValue.Value->Size ||
            Query.FrameMemorySize > IndexValue.Value->Size - SliceOffset)
          continue;
        IndexValue = resolverValue(
            resolverSlice(IndexValue.Value, SliceOffset, Query.FrameMemorySize,
                          consumeEvidence, &EvidenceBudgetExhausted));
      }
      if (!consumeEvidence())
        break;
      AllowedValues.push_back(IndexValue.Value);
    }
    if (EvidenceBudgetExhausted || QueryResolverAnalysisIncomplete) {
      markIncomplete(QueryIndex, QueryResolverDepthExceeded);
      continue;
    }
    if (AllowedValues.empty())
      continue;

    enum class MatchState : uint8_t { Active, No, Yes };
    std::map<const ResolverValueExpr *, MatchState> MatchMemo;
    bool QueryBudgetExhausted = false;
    auto failLocalMatchWork = [&] {
      QueryBudgetExhausted = true;
      return false;
    };
    auto consumeMatchMemoLookup = [&] {
      return consumeMatchWork(orderedSetLookupWork(MatchMemo.size()));
    };
    auto consumeMatchMemoInsert = [&] {
      const size_t Lookup = orderedSetLookupWork(MatchMemo.size());
      if (Lookup > std::numeric_limits<size_t>::max() - 5)
        return consumeMatchWork(std::numeric_limits<size_t>::max());
      return consumeMatchWork(Lookup + 5);
    };

    // Defined-at-point MayDepend alternatives are immutable occurrence
    // identities.  Once every resolved alternative has the canonical direct
    // D-root shape, index those exact identities instead of rescanning all R
    // roots at every node in the candidate DAG.  A noncanonical alternative
    // falls back to the structural matcher below, preserving all extension and
    // merge semantics of ordinary queries.
    using OccurrenceRootMatchKey = std::pair<uint16_t, std::string_view>;
    std::set<OccurrenceRootMatchKey> OccurrenceRootIndex;
    // Worst-case fixed checks performed by the canonical-root predicate below.
    // Root bytes and ordered-set comparisons are charged separately.
    constexpr size_t OccurrenceRootCanonicalCheckWork = 17;
    auto isCanonicalDefinedOccurrenceRoot = [](const ResolverValue &Value) {
      return Value && Value->K == ResolverValueExpr::Kind::Root &&
             Value->Size != 0 && Value->SliceOffset == 0 &&
             Value->Constant == 0 &&
             Value->Provenance == ConstantAddressProvenance::Unknown &&
             Value->AddressOwnerVA == InvalidVA && Value->Root.size() >= 2 &&
             Value->Root[0] == 'D' && Value->Root[1] == ':' &&
             Value->Opcode == NdOp::NOP && !Value->HasOpcode &&
             Value->ConstraintKind == ResolverConstraintKind::None &&
             !Value->ContainsMerge && !Value->ScalarModelOrigin &&
             !Value->Input && Value->Inputs.empty();
    };
    auto consumeOccurrenceRootLookup = [&](std::string_view Root, size_t Count,
                                           size_t RetainedNodeWork = 0) {
      const size_t Lookup = orderedSetLookupWork(Count);
      if (Root.size() == std::numeric_limits<size_t>::max())
        return failLocalMatchWork();
      const size_t KeyWork = Root.size() + 1; // Size plus root bytes.
      if (KeyWork > std::numeric_limits<size_t>::max() / Lookup)
        return failLocalMatchWork();
      const size_t ComparisonWork = KeyWork * Lookup;
      if (RetainedNodeWork >
          std::numeric_limits<size_t>::max() - ComparisonWork)
        return failLocalMatchWork();
      if (!consumeMatchWork(ComparisonWork + RetainedNodeWork))
        return failLocalMatchWork();
      return true;
    };
    bool UseOccurrenceRootIndex =
        Query.Relation == JumpTableValueRelation::MayDepend &&
        Query.UseDefinedAlternativesAsOccurrenceRoots;
    if (UseOccurrenceRootIndex) {
      for (const ResolverValue &Allowed : AllowedValues) {
        if (!consumeMatchWork(OccurrenceRootCanonicalCheckWork)) {
          failLocalMatchWork();
          break;
        }
        if (!isCanonicalDefinedOccurrenceRoot(Allowed)) {
          UseOccurrenceRootIndex = false;
          break;
        }
      }
    }
    if (UseOccurrenceRootIndex && !QueryBudgetExhausted) {
      // The retained key borrows the immutable ResolverValue string.  Charge
      // comparisons plus the fixed ordered-node lifetime before allocation;
      // AllowedValues keeps every backing node alive until matching ends.
      constexpr size_t OccurrenceRootIndexNodeWork = 5;
      for (const ResolverValue &Allowed : AllowedValues) {
        if (!consumeOccurrenceRootLookup(Allowed->Root,
                                         OccurrenceRootIndex.size(),
                                         OccurrenceRootIndexNodeWork))
          break;
        OccurrenceRootIndex.emplace(Allowed->Size, Allowed->Root);
      }
    }
    std::function<bool(const ResolverValue &, unsigned)> MatchesAllowed =
        [&](const ResolverValue &Value, unsigned Depth) {
          if (!Value)
            return false;
          if (Depth > MaxResolverDepth) {
            QueryBudgetExhausted = true;
            return false;
          }
          if (!consumeMatchWork() || !consumeMatchMemoLookup()) {
            QueryBudgetExhausted = true;
            return false;
          }
          auto MemoIt = MatchMemo.find(Value.get());
          if (MemoIt != MatchMemo.end()) {
            if (MemoIt->second == MatchState::Active) {
              QueryBudgetExhausted = true;
              Complete = false;
              return false;
            }
            return MemoIt->second == MatchState::Yes;
          }
          if (!consumeMatchMemoInsert()) {
            QueryBudgetExhausted = true;
            return false;
          }
          MemoIt = MatchMemo.try_emplace(Value.get(), MatchState::Active).first;
          bool Matches = false;
          if (UseOccurrenceRootIndex) {
            if (!consumeMatchWork(OccurrenceRootCanonicalCheckWork)) {
              QueryBudgetExhausted = true;
            } else if (isCanonicalDefinedOccurrenceRoot(Value)) {
              if (!consumeOccurrenceRootLookup(Value->Root,
                                               OccurrenceRootIndex.size())) {
                QueryBudgetExhausted = true;
              } else {
                Matches =
                    OccurrenceRootIndex.count(
                        {Value->Size, std::string_view(Value->Root)}) != 0;
              }
            }
          } else {
            for (const ResolverValue &Allowed : AllowedValues) {
              if (!consumeMatchWork()) {
                QueryBudgetExhausted = true;
                break;
              }
              if (sameAllowedValue(Value, Allowed,
                                   Query.RequireExactAddressOwner) ||
                  (Query.AllowZeroExtension && Value->Size < Allowed->Size &&
                   sameAllowedValue(resolverExtend(Value, Allowed->Size, false,
                                                   consumeMatchWork,
                                                   &MatchBudgetExhausted),
                                    Allowed, Query.RequireExactAddressOwner)) ||
                  (Query.AllowZeroExtension && Allowed->Size < Value->Size &&
                   sameAllowedValue(Value,
                                    resolverExtend(Allowed, Value->Size, false,
                                                   consumeMatchWork,
                                                   &MatchBudgetExhausted),
                                    Query.RequireExactAddressOwner)) ||
                  (Query.AllowSignExtension && Value->Size < Allowed->Size &&
                   sameAllowedValue(resolverExtend(Value, Allowed->Size, true,
                                                   consumeMatchWork,
                                                   &MatchBudgetExhausted),
                                    Allowed, Query.RequireExactAddressOwner)) ||
                  (Query.AllowSignExtension && Allowed->Size < Value->Size &&
                   sameAllowedValue(Value,
                                    resolverExtend(Allowed, Value->Size, true,
                                                   consumeMatchWork,
                                                   &MatchBudgetExhausted),
                                    Query.RequireExactAddressOwner)) ||
                  (Query.AllowZeroExtension &&
                   resolverNumericOccurrenceExtensionMatches(
                       Value, Allowed, /*Signed=*/false,
                       Query.RequireExactAddressOwner, sameAllowedValue,
                       consumeMatchWork, &MatchBudgetExhausted)) ||
                  (Query.AllowSignExtension &&
                   resolverNumericOccurrenceExtensionMatches(
                       Value, Allowed, /*Signed=*/true,
                       Query.RequireExactAddressOwner, sameAllowedValue,
                       consumeMatchWork, &MatchBudgetExhausted)) ||
                  (Query.AllowZeroExtension &&
                   (maskedLaneZeroExtends(Value, Allowed,
                                          Query.RequireExactAddressOwner) ||
                    maskedLaneZeroExtends(Allowed, Value,
                                          Query.RequireExactAddressOwner))) ||
                  (Query.AllowZeroExtension &&
                   sameUnsignedBitfieldExtract(
                       Value, Allowed, Query.RequireExactAddressOwner))) {
                Matches = true;
                break;
              }
            }
          }
          if (!Matches && Query.Relation == JumpTableValueRelation::MayDepend) {
            if (Value->Input)
              Matches = MatchesAllowed(Value->Input, Depth + 1);
            if (!Matches && !Value->Inputs.empty())
              Matches = std::any_of(Value->Inputs.begin(), Value->Inputs.end(),
                                    [&](const ResolverValue &Arm) {
                                      return MatchesAllowed(Arm, Depth + 1);
                                    });
          } else if (!Matches && Value->K == ResolverValueExpr::Kind::Merge &&
                     !Value->Inputs.empty()) {
            Matches = std::all_of(Value->Inputs.begin(), Value->Inputs.end(),
                                  [&](const ResolverValue &Arm) {
                                    return MatchesAllowed(Arm, Depth + 1);
                                  });
          }
          MemoIt->second = Matches ? MatchState::Yes : MatchState::No;
          return Matches;
        };
    Results[QueryIndex] = MatchesAllowed(CandidateValue.Value, /*Depth=*/0);
    const bool AnchorCompletedLoopMerge =
        CandidateValue.Value && !CandidateValue.Value->ContainsMerge &&
        std::any_of(AllowedValues.begin(), AllowedValues.end(),
                    [](const ResolverValue &Allowed) {
                      return Allowed && Allowed->ContainsMerge;
                    });
    if (!Results[QueryIndex] && !QueryBudgetExhausted &&
        !MatchBudgetExhausted && !EvidenceBudgetExhausted &&
        CandidateRetryKey && AnchorCompletedLoopMerge) {
      // A loop query can first encounter its candidate while a transparent
      // predecessor cycle is active, then complete the same lane while
      // resolving a later authenticated anchor.  Retry the exact candidate
      // occurrence once after all anchors are available.  The memo key still
      // includes the precise block/use point and lane, so this cannot equate
      // different definitions; it only removes evaluation-order dependence
      // within one immutable graph snapshot.
      if (!consumeMemoLookup(ValueKeyWork, ValueMemo.size())) {
        markIncomplete(QueryIndex);
      } else {
        ValueMemo.erase(*CandidateRetryKey);
        ++ResolverMemoGeneration;
        ResolverResult Retried = resolveValue(
            CandidateRetryBlock, CandidateRetryBefore, Query.Candidate,
            /*Depth=*/0);
        if (Retried.Kind == ResolverResultKind::Value && Retried.Value)
          Results[QueryIndex] = MatchesAllowed(Retried.Value, /*Depth=*/0);
        if (QueryResolverAnalysisIncomplete)
          markIncomplete(QueryIndex, QueryResolverDepthExceeded);
      }
    }
    if (QueryBudgetExhausted || MatchBudgetExhausted ||
        EvidenceBudgetExhausted) {
      markIncomplete(QueryIndex, MatchBudgetExhausted && MatchBudget == 0 &&
                                     !EvidenceBudgetExhausted);
    } else if (Results[QueryIndex] && DiscoveredConstant && QueryConstants) {
      (*QueryConstants)[QueryIndex] = DiscoveredConstant;
    }
    // A known producer is sufficient to establish MayDepend even beside an
    // unresolved input. A negative result must account for every input: an
    // implicit call clobber cannot become independent merely because a COPY,
    // cast or partial-register write wrapped it in a stable occurrence.
    if (!Results[QueryIndex] &&
        Query.Relation == JumpTableValueRelation::MayDepend &&
        CandidateValue.Value &&
        CandidateValue.Value->ContainsUnresolvedDependencies)
      markIncomplete(QueryIndex);
  }
  // A shared allowance belongs to the complete query transaction.  Do not
  // expose an order-dependent successful prefix when graph/value/match or
  // symbolic work runs out in a later query.
  if (EvidenceBudgetExhausted || MatchBudgetExhausted ||
      SymbolBudgetExhausted) {
    std::fill(Results.begin(), Results.end(), false);
    if (QueryAnalysisComplete)
      std::fill(QueryAnalysisComplete->begin(), QueryAnalysisComplete->end(),
                false);
    if (QueryUnsignedFeasibleMasks)
      std::fill(QueryUnsignedFeasibleMasks->begin(),
                QueryUnsignedFeasibleMasks->end(), JumpTableFeasibleSet{});
    if (QueryConstants)
      std::fill(QueryConstants->begin(), QueryConstants->end(), std::nullopt);
    Complete = false;
  }
  if (AnalysisComplete)
    *AnalysisComplete = Complete;
  // Fixed match-work and reconstruction-depth limits are deterministic for
  // this exact ordered batch. Retain only those refusals, preserving both
  // failed queries and independently completed queries. Outer exhaustion,
  // solver uncertainty and other unknowns remain uncached. Changing a limit
  // or proof context must run the analysis again.
  const bool RepeatableRefusal =
      HasRepeatableRefusal && !NonRepeatableAnalysisIncomplete;
  if ((Complete || RepeatableRefusal) && !EvidenceBudgetExhausted &&
      !SymbolBudgetExhausted && !UsedPointerSymbol &&
      !UsedCurrentImageEvidence && ReusedGraph)
    ReusedGraph->rememberValueBatch(
        *this, Queries, MaxResolverDepth, InitialMatchBudget, Complete, Results,
        QueryAnalysisComplete, QueryUnsignedFeasibleMasks, QueryConstants,
        GraphWorkBudget ? ValueWorkBefore - *GraphWorkBudget : 0);
  return Results;
}

bool relativeTargetTransformUsesPointerWidth(NdOp Opcode,
                                             uint16_t DynamicInputSize,
                                             uint16_t OtherInputSize,
                                             uint16_t OutputSize,
                                             uint16_t PointerSize) {
  if (PointerSize == 0 || DynamicInputSize == 0 || OutputSize == 0)
    return false;
  switch (Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    return DynamicInputSize < PointerSize && OutputSize == PointerSize;
  case NdOp::INT_MULT:
  case NdOp::INT_LEFT:
    return DynamicInputSize == PointerSize && OutputSize == PointerSize;
  case NdOp::INT_ADD:
    return DynamicInputSize == PointerSize && OtherInputSize == PointerSize &&
           OutputSize == PointerSize;
  default:
    return false;
  }
}

// A complete block prefix can prove a local relation from arbitrary incoming
// registers. It cannot borrow predecessor, storage, or guarded-edge facts.
std::unique_ptr<CFGBuilder>
CFGBuilder::localTableLoadProof(va_t LastAddr,
                                const JumpTableValueOccurrence &Load,
                                size_t *AggregateEvidenceBudget) const {
  if (!JumpTableProofContextComplete || !CurrentImg)
    return nullptr;
  auto consumeWork = [&](size_t Amount) {
    return consumeResolverGraphWork(AggregateEvidenceBudget, Amount);
  };
  auto consumeProduct = [&](size_t Count, size_t Cost) {
    if (Count && Cost > std::numeric_limits<size_t>::max() / Count) {
      if (AggregateEvidenceBudget)
        *AggregateEvidenceBudget = 0;
      return false;
    }
    return consumeWork(Count * Cost);
  };
  if (!consumeWork(orderedSetLookupWork(BlockStarts.size())))
    return nullptr;
  auto StartIt = BlockStarts.upper_bound(LastAddr);
  if (StartIt == BlockStarts.begin())
    return nullptr;
  va_t Begin = *std::prev(StartIt);
  const auto includeRoots = [&](const auto &Roots) {
    if (!consumeWork(orderedSetLookupWork(Roots.size())))
      return false;
    auto It = Roots.upper_bound(LastAddr);
    if (It != Roots.begin())
      Begin = std::max(Begin, *std::prev(It));
    return true;
  };
  if (!includeRoots(PersistentCFGRoots) ||
      (ActiveJumpTableProofRoots &&
       !includeRoots(*ActiveJumpTableProofRoots)) ||
      !consumeWork(orderedSetLookupWork(DiscoveredCodeRefSources.size())))
    return nullptr;
  auto Root = DiscoveredCodeRefSources.upper_bound(LastAddr);
  if (Root != DiscoveredCodeRefSources.begin())
    Begin = std::max(Begin, std::prev(Root)->first);
  if (Begin > Load.Addr || !consumeWork(2 * orderedSetLookupWork(Insns.size())))
    return nullptr;
  auto First = Insns.lower_bound(Begin);
  auto End = Insns.upper_bound(LastAddr);
  // The local invocation already owns the complete interval: do not recurse.
  if (First == Insns.begin() && End == Insns.end())
    return nullptr;
  if (!consumeWork(16))
    return nullptr;
  // The local builder treats Begin as a fresh entry. It must not seed
  // t9 from a block in the middle of this procedure.
  if (Begin != CurrentFuncEntry && CurrentImg->MIPS && CurrentImg->MIPS->PICGP)
    return nullptr;
  auto Local = std::make_unique<CFGBuilder>();
  Local->CurrentImg = CurrentImg;
  Local->CurrentFuncEntry = Begin;
  Local->JumpTableProofContextComplete = true;
  Local->PersistentCFGRoots.insert(Begin);
  Local->BlockStarts.insert(Begin);
  va_t Next = Begin;
  for (auto It = First; It != End; ++It) {
    const InsnRecord &Insn = It->second;
    if (!consumeWork(16) || !consumeProduct(Insn.Ops.size(), 3) ||
        !consumeProduct(Insn.JumpTableTargets.size(), 3))
      return nullptr;
    if (Insn.Addr != Next || Insn.Size == 0 ||
        Insn.Size > InvalidVA - Insn.Addr || Insn.IsInstructionGuard ||
        Insn.IsCall || Insn.IsRet || Insn.IsOpaqueTerminator ||
        Insn.IsResumableTerminator || (Insn.IsBranch && Insn.Addr != LastAddr))
      return nullptr;
    for (const LowOp &Op : Insn.Ops) {
      switch (Op.Opcode) {
      case NdOp::COPY:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_AND:
      case NdOp::INT_OR:
      case NdOp::INT_XOR:
      case NdOp::INT_SEXT:
      case NdOp::INT_ZEXT:
      case NdOp::INT_LEFT:
      case NdOp::INT_RIGHT:
      case NdOp::INT_ASHR:
      case NdOp::INT_MULT:
      case NdOp::INT_NEGATE:
      case NdOp::INT_NOT:
      case NdOp::CONCAT:
      case NdOp::SUBBYTES:
        break;
      case NdOp::INTRINSIC:
        if (!originalAArch64TableLoad(Op))
          return nullptr;
        [[fallthrough]];
      case NdOp::LOAD:
        if (Op.Addr != Load.Addr || Op.Seq != Load.Seq)
          return nullptr;
        break;
      case NdOp::INDIR_BR:
        if (Insn.Addr != LastAddr)
          return nullptr;
        break;
      default:
        return nullptr;
      }
    }
    if (!consumeWork(orderedSetLookupWork(Local->Insns.size())))
      return nullptr;
    Local->Insns.emplace(It->first, Insn);
    Next = Insn.Addr + Insn.Size;
  }
  auto Last = Local->Insns.find(LastAddr);
  if (Last == Local->Insns.end())
    return nullptr;
  Last->second.JumpTableTargets.clear();
  return Local;
}

bool CFGBuilder::branchTargetDependsOnTableLoad(
    const InsnRecord &Rec, const JumpTableInfo &Info,
    size_t *AggregateEvidenceBudget, bool *AnalysisComplete,
    bool UseDefinedAlternativesAsRoots,
    const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides,
    bool UseGroupContext) const {
  if (UseGroupContext && GuardedGroupProofContext)
    CertifiedEdgeOverrides = &GuardedGroupProofContext->Edges;
  if (AnalysisComplete)
    *AnalysisComplete = false;
  RequestedCompleteJumpTableProof = true;
  if (!JumpTableProofContextComplete || !CurrentImg)
    return false;

  bool Complete = true;
  struct CompletionPublisher {
    bool *Output;
    const bool &Complete;
    ~CompletionPublisher() {
      if (Output)
        *Output = Complete;
    }
  } PublishCompletion{AnalysisComplete, Complete};
  if (Info.TargetLoads.empty())
    return false;

  ResolverQueryScope QueryScope(*this);

  auto sameVar = [](const NdVar &A, const NdVar &B) {
    return A.Space == B.Space && A.Offset == B.Offset && A.Size == B.Size;
  };
  auto consumeWork = [&](size_t Amount = 1) {
    if (!consumeResolverGraphWork(AggregateEvidenceBudget, Amount)) {
      Complete = false;
      return false;
    }
    return true;
  };
  auto consumeProduct = [&](size_t Count, size_t Cost) {
    if (AggregateEvidenceBudget && Count != 0 &&
        Cost > std::numeric_limits<size_t>::max() / Count) {
      *AggregateEvidenceBudget = 0;
      Complete = false;
      return false;
    }
    return consumeWork(Count * Cost);
  };
  auto ensureAppendCapacity = [&](auto &Values, size_t Additional = 1) {
    const size_t Max = std::numeric_limits<size_t>::max();
    if (Additional > Max - Values.size()) {
      if (AggregateEvidenceBudget)
        *AggregateEvidenceBudget = 0;
      Complete = false;
      return false;
    }
    const size_t Required = Values.size() + Additional;
    if (Required <= Values.capacity())
      return true;
    const size_t Doubled =
        Values.capacity() == 0
            ? size_t{1}
            : (Values.capacity() > Max / 2 ? Max : Values.capacity() * 2);
    const size_t NewCapacity = std::max(Required, Doubled);
    if (NewCapacity == Max) {
      if (AggregateEvidenceBudget)
        *AggregateEvidenceBudget = 0;
      Complete = false;
      return false;
    }
    if (!consumeProduct(NewCapacity, 2) || !consumeWork(Values.size()))
      return false;
    Values.reserve(NewCapacity);
    return true;
  };
  // A local proof uses the same value resolver with arbitrary block inputs.
  // Only a positive, complete proof replaces the full-graph query.
  if (Info.TargetLoads.size() == 1 && !GuardedGroupProofContext &&
      (!CertifiedEdgeOverrides || CertifiedEdgeOverrides->empty())) {
    if (auto Local = localTableLoadProof(Rec.Addr, Info.TargetLoads.front(),
                                         AggregateEvidenceBudget)) {
      bool LocalComplete = false;
      if (Local->branchTargetDependsOnTableLoad(
              Local->Insns.at(Rec.Addr), Info, AggregateEvidenceBudget,
              &LocalComplete, UseDefinedAlternativesAsRoots, nullptr, false) &&
          LocalComplete)
        return true;
    }
    if (AggregateEvidenceBudget && *AggregateEvidenceBudget == 0) {
      Complete = false;
      return false;
    }
  }

  const size_t MaxProofQueries =
      AggregateEvidenceBudget ? limits::kMaxJumpTableRoleMatchEvidenceWork
                              : limits::kMaxJumpTableEntries;

  const LowOp *IndirectBranch = nullptr;
  for (const LowOp &Op : Rec.Ops) {
    if (!consumeWork())
      return false;
    if (Op.Opcode == NdOp::INDIR_BR && Op.NumInputs >= 1)
      IndirectBranch = &Op;
  }
  if (!IndirectBranch || IndirectBranch->Inputs[0].isConst())
    return false;

  enum TransformState : uint8_t {
    TargetRaw = 0,
    TargetExtended = 1u << 0,
    TargetScaled = 1u << 1,
    TargetAnchored = 1u << 2,
  };
  struct DerivedOccurrence {
    JumpTableValueOccurrence Occurrence;
    uint8_t State = TargetRaw;
  };
  if (!consumeWork(2))
    return false;
  std::vector<DerivedOccurrence> Derived;
  const uint16_t PointerSize = CurrentImg->getPointerSize();
  va_t LexicalTransformBegin = Rec.Addr;
  if (PointerSize == 0)
    return false;
  for (const JumpTableValueOccurrence &Occurrence : Info.TargetLoads) {
    if (!ensureAppendCapacity(Derived) || !consumeWork())
      return false;
    if (Occurrence.Addr == InvalidVA || Occurrence.Seq < 0 ||
        (!Occurrence.Value.isReg() && !Occurrence.Value.isTemp()) ||
        Occurrence.Value.Size == 0 || !Occurrence.DefinedAtPoint)
      return false;
    const LowOp *TargetLoad = nullptr;
    for (const auto &[Addr, Insn] : Insns) {
      (void)Addr;
      if (!consumeWork())
        return false;
      for (const LowOp &Op : Insn.Ops) {
        if (!consumeWork())
          return false;
        if (Op.Addr == Occurrence.Addr && Op.Seq == Occurrence.Seq &&
            (Op.Opcode == NdOp::LOAD || originalAArch64TableLoad(Op)) &&
            sameVar(Op.Output, Occurrence.Value)) {
          TargetLoad = &Op;
          break;
        }
      }
    }
    if (!TargetLoad || TargetLoad->Output.Size != Info.EntrySize ||
        TargetLoad->Output.Size > PointerSize)
      return false;
    // An absolute code-pointer table already yields the final pointer and may
    // not be reinterpreted as a relative offset.  Conversely, a relative or
    // compact table begins with an entry-sized offset whose declared
    // extension/scale/anchor transform must be observed before publication.
    // An absolute entry narrower than a pointer, as 64-bit RISC-V code at low
    // addresses keeps them, must be seen to be extended.
    if (!consumeWork())
      return false;
    LexicalTransformBegin = std::min(LexicalTransformBegin, TargetLoad->Addr);
    Derived.push_back({{TargetLoad->Output, TargetLoad->Addr, TargetLoad->Seq,
                        /*DefinedAtPoint=*/true},
                       TargetRaw});
  }

  uint8_t RequiredState = TargetRaw;
  if (Info.EntrySize < PointerSize)
    RequiredState |= TargetExtended;
  if (Info.IsRelative) {
    if (Info.EntryScale > 1)
      RequiredState |= TargetScaled;
    RequiredState |= TargetAnchored;
  }
  const va_t ExpectedAnchor =
      Info.HasTargetBase ? Info.TargetBase : Info.BaseAddr;
  // A linked i386 image materializes its GOT address from a get-PC value and
  // a scalar GOTPC immediate, so that exact anchor carries no address
  // provenance.  Like the GOT model of an object, it may be reloaded from a
  // private frame spill that calls and foreign stores cannot reach.
  const bool LinkedI386GOTAnchor =
      Info.IsRelative && Info.HasTargetBase &&
      CurrentImg->linkedI386GlobalOffsetTable() == Info.TargetBase;
  const size_t InitialDerivedCount = Derived.size();

  auto alternativesFor = [&](uint8_t State)
      -> std::optional<std::vector<JumpTableValueOccurrence>> {
    if (!consumeWork(2))
      return std::nullopt;
    std::vector<JumpTableValueOccurrence> Alternatives;
    for (const DerivedOccurrence &D : Derived) {
      if (!consumeWork())
        return std::nullopt;
      if (D.State == State) {
        if (!ensureAppendCapacity(Alternatives) || !consumeWork())
          return std::nullopt;
        Alternatives.push_back(D.Occurrence);
      }
    }
    return Alternatives;
  };
  auto alreadyDerived = [&](const LowOp &Op,
                            uint8_t State) -> std::optional<bool> {
    for (const DerivedOccurrence &D : Derived) {
      if (!consumeWork())
        return std::nullopt;
      if (D.State == State && D.Occurrence.Addr == Op.Addr &&
          D.Occurrence.Seq == Op.Seq && sameVar(D.Occurrence.Value, Op.Output))
        return true;
    }
    return false;
  };

  struct PendingTransform {
    const LowOp *Op = nullptr;
    uint8_t ResultState = TargetRaw;
    std::vector<size_t> QueryIndices;
  };

  // Grow exact transform states, batching every point-sensitive value query in
  // a pass through one resolver session.  State transitions encode the table
  // role: absolute pointers never accept anchor/scale arithmetic; relative
  // entries must perform the declared extension, optional scale, and exactly
  // one target-anchor add before they can reach INDIR_BR.
  bool TransformFixedPoint = false;
  // Unresolved candidate transforms widen nothing.  Remember them so a later
  // negative branch proof stays incomplete instead of becoming definitive.
  bool TransformCandidateIncomplete = false;
  bool RestrictToLexicalTargetRegion =
      RequiredState != TargetRaw && LexicalTransformBegin <= Rec.Addr;
  bool UsedLexicalTargetRegion = false;
  for (int Pass = 0; Pass < limits::kMaxSliceDepth; ++Pass) {
    if (!consumeWork(4))
      return false;
    std::vector<JumpTableValueQuery> Queries;
    std::vector<PendingTransform> Pending;
    auto addQuery = [&](const NdVar &Candidate, const LowOp &Use,
                        llvm::ArrayRef<JumpTableValueOccurrence> Alternatives)
        -> std::optional<size_t> {
      if (Queries.size() >= MaxProofQueries) {
        Complete = false;
        return std::nullopt;
      }
      // JumpTableValueQuery owns four vector objects.  Pay their fixed
      // lifetimes, the retained outer element, and the exact alternatives
      // buffer/elements before either vector can allocate.
      if (!consumeWork(9) || !consumeProduct(Alternatives.size(), 3) ||
          !ensureAppendCapacity(Queries))
        return std::nullopt;
      const size_t Index = Queries.size();
      JumpTableValueQuery Query;
      Query.Candidate = Candidate;
      Query.UseAddr = Use.Addr;
      Query.UseSeq = Use.Seq;
      Query.UseDefinedAlternativesAsOccurrenceRoots =
          RestrictToLexicalTargetRegion || UseDefinedAlternativesAsRoots;
      Query.AllowPrivateFrameMemoryAcrossCalls =
          I386GOTOFFPrivateFrameModelAuthenticated || LinkedI386GOTAnchor;
      Query.Alternatives.reserve(Alternatives.size());
      Query.Alternatives.insert(Query.Alternatives.end(), Alternatives.begin(),
                                Alternatives.end());
      Queries.push_back(std::move(Query));
      return Index;
    };
    // In the lexical pass an operation continues the chain only through an
    // input whose nearest earlier write in the region is an occurrence already
    // derived in that state.  Like the region, this filters the search alone:
    // the queries still prove each step, and a chain it misses falls back to
    // the whole-graph pass.  Unfiltered, every operation asks about every
    // derived occurrence, and an address computation asks the resolver for the
    // whole value of a loop-carried index (bash's lexer spent 524 Mi there).
    std::map<std::tuple<uint8_t, uint64_t, uint16_t>, std::pair<va_t, int>>
        LexicalWrites;
    auto lexicallyDerived = [&](const NdVar &Input, uint8_t State) {
      if (!RestrictToLexicalTargetRegion)
        return true;
      if (!consumeWork(1 + Derived.size()))
        return false;
      const auto Write = LexicalWrites.find(
          {static_cast<uint8_t>(Input.Space), Input.Offset, Input.Size});
      if (Write == LexicalWrites.end())
        return false;
      return std::any_of(
          Derived.begin(), Derived.end(), [&](const DerivedOccurrence &D) {
            return D.State == State && sameVar(D.Occurrence.Value, Input) &&
                   D.Occurrence.Addr == Write->second.first &&
                   D.Occurrence.Seq == Write->second.second;
          });
    };
    auto addPending = [&](const LowOp &Op, uint8_t State,
                          llvm::ArrayRef<size_t> QueryIndices) {
      const std::optional<bool> Already = alreadyDerived(Op, State);
      if (!Already)
        return false;
      if (*Already)
        return true;
      // PendingTransform owns one nested vector.  Prepay its fixed lifetime,
      // exact buffer/elements, the retained outer element, and the outer
      // capacity transition before construction.
      if (!consumeWork(3) || !consumeProduct(QueryIndices.size(), 3) ||
          !ensureAppendCapacity(Pending))
        return false;
      PendingTransform Candidate;
      Candidate.Op = &Op;
      Candidate.ResultState = State;
      Candidate.QueryIndices.reserve(QueryIndices.size());
      Candidate.QueryIndices.insert(Candidate.QueryIndices.end(),
                                    QueryIndices.begin(), QueryIndices.end());
      Pending.push_back(std::move(Candidate));
      return true;
    };

    for (const auto &[Addr, Insn] : Insns) {
      if (!consumeWork())
        return false;
      // First search the lexical region from the authenticated table load to
      // the indirect branch.  Compilers normally keep the sign/zero extend,
      // scale and target-base add in this short region; proving it first
      // avoids resolving every unrelated vector operation in a large loop.
      // If it does not contain a complete target chain, the next pass drops
      // this search-only filter and retains the original whole-graph proof.
      if (RestrictToLexicalTargetRegion &&
          (Addr < LexicalTransformBegin || Addr > Rec.Addr))
        continue;
      if (Insn.IsInstructionGuard)
        continue; // a predicated write is not a necessary target source
      for (const LowOp &Op : Insn.Ops) {
        if (!consumeWork())
          return false;
        if ((!Op.Output.isReg() && !Op.Output.isTemp()) || Op.Output.Size == 0)
          continue;
        for (uint8_t State = TargetRaw; State <= RequiredState; ++State) {
          if (!consumeWork())
            return false;
          auto Alternatives = alternativesFor(State);
          if (!Alternatives)
            return false;
          if (Alternatives->empty())
            continue;
          switch (Op.Opcode) {
          case NdOp::COPY:
            if (Op.NumInputs >= 1) {
              uint8_t Next = State;
              if (Op.Inputs[0].Size < Op.Output.Size) {
                if (Info.IsSigned || !(RequiredState & TargetExtended) ||
                    (State & (TargetScaled | TargetAnchored)) ||
                    Op.Output.Size > PointerSize)
                  break;
                // Some lifters materialize compact values through an
                // architecture-register width before widening to the guest
                // pointer (e.g. u8 -> w32 -> x64).  Preserve that intermediate
                // value in the raw state; only the complete pointer-width
                // result satisfies TargetExtended.
                if (relativeTargetTransformUsesPointerWidth(
                        Op.Opcode, Op.Inputs[0].Size, 0, Op.Output.Size,
                        PointerSize))
                  Next |= TargetExtended;
              } else if (Op.Inputs[0].Size != Op.Output.Size) {
                break;
              }
              if (!lexicallyDerived(Op.Inputs[0], State))
                break;
              auto Query = addQuery(Op.Inputs[0], Op, *Alternatives);
              if (!Query ||
                  !addPending(Op, Next, llvm::ArrayRef<size_t>(&*Query, 1)))
                return false;
            }
            break;
          case NdOp::INT_ZEXT:
          case NdOp::INT_SEXT:
            if (Op.NumInputs >= 1 && (RequiredState & TargetExtended) &&
                !(State & (TargetScaled | TargetAnchored)) &&
                Op.Inputs[0].Size < Op.Output.Size &&
                Op.Output.Size <= PointerSize &&
                ((Info.IsSigned && Op.Opcode == NdOp::INT_SEXT) ||
                 (!Info.IsSigned && Op.Opcode == NdOp::INT_ZEXT)) &&
                lexicallyDerived(Op.Inputs[0], State)) {
              auto Query = addQuery(Op.Inputs[0], Op, *Alternatives);
              if (!Query ||
                  !addPending(Op,
                              State | (relativeTargetTransformUsesPointerWidth(
                                           Op.Opcode, Op.Inputs[0].Size, 0,
                                           Op.Output.Size, PointerSize)
                                           ? TargetExtended
                                           : TargetRaw),
                              llvm::ArrayRef<size_t>(&*Query, 1)))
                return false;
            }
            break;
          case NdOp::SUBBYTES:
            if (Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
                Op.Inputs[1].Offset == 0 &&
                Op.Inputs[0].Size == Op.Output.Size &&
                lexicallyDerived(Op.Inputs[0], State)) {
              auto Query = addQuery(Op.Inputs[0], Op, *Alternatives);
              if (!Query ||
                  !addPending(Op, State, llvm::ArrayRef<size_t>(&*Query, 1)))
                return false;
            }
            break;
          case NdOp::INT_MULT:
            if (Op.NumInputs >= 2 && Info.IsRelative && Info.EntryScale > 1 &&
                !(State & TargetScaled) && !(State & TargetAnchored) &&
                (!(RequiredState & TargetExtended) || (State & TargetExtended)))
              for (int Side = 0; Side < 2; ++Side)
                if (Op.Inputs[1 - Side].isConst() &&
                    Op.Inputs[1 - Side].Offset == Info.EntryScale &&
                    relativeTargetTransformUsesPointerWidth(
                        Op.Opcode, Op.Inputs[Side].Size,
                        Op.Inputs[1 - Side].Size, Op.Output.Size,
                        PointerSize) &&
                    lexicallyDerived(Op.Inputs[Side], State)) {
                  auto Query = addQuery(Op.Inputs[Side], Op, *Alternatives);
                  if (!Query || !addPending(Op, State | TargetScaled,
                                            llvm::ArrayRef<size_t>(&*Query, 1)))
                    return false;
                }
            break;
          case NdOp::INT_LEFT:
            if (Op.NumInputs >= 2 && Info.IsRelative && Info.EntryScale > 1 &&
                !(State & TargetScaled) && !(State & TargetAnchored) &&
                (!(RequiredState & TargetExtended) ||
                 (State & TargetExtended)) &&
                Op.Inputs[1].isConst() && Op.Inputs[1].Offset < 64 &&
                (uint64_t{1} << Op.Inputs[1].Offset) == Info.EntryScale &&
                relativeTargetTransformUsesPointerWidth(
                    Op.Opcode, Op.Inputs[0].Size, Op.Inputs[1].Size,
                    Op.Output.Size, PointerSize) &&
                lexicallyDerived(Op.Inputs[0], State)) {
              auto Query = addQuery(Op.Inputs[0], Op, *Alternatives);
              if (!Query || !addPending(Op, State | TargetScaled,
                                        llvm::ArrayRef<size_t>(&*Query, 1)))
                return false;
            }
            break;
          case NdOp::INT_ADD:
            if (Op.NumInputs >= 2 && Info.IsRelative &&
                !(State & TargetAnchored) &&
                (!(RequiredState & TargetExtended) ||
                 (State & TargetExtended)) &&
                (!(RequiredState & TargetScaled) || (State & TargetScaled))) {
              for (int Side = 0; Side < 2; ++Side) {
                if (!relativeTargetTransformUsesPointerWidth(
                        Op.Opcode, Op.Inputs[Side].Size,
                        Op.Inputs[1 - Side].Size, Op.Output.Size,
                        PointerSize) ||
                    !lexicallyDerived(Op.Inputs[Side], State))
                  continue;
                std::array<size_t, 2> QueryIndices{};
                size_t QueryCount = 0;
                auto Dynamic = addQuery(Op.Inputs[Side], Op, *Alternatives);
                if (!Dynamic)
                  return false;
                QueryIndices[QueryCount++] = *Dynamic;
                const NdVar &Anchor = Op.Inputs[1 - Side];
                if (Anchor.isConst()) {
                  if (!isExactAddressProvenance(Anchor.Provenance) ||
                      static_cast<va_t>(Anchor.Offset) != ExpectedAnchor)
                    continue;
                } else if (Anchor.isReg() || Anchor.isTemp()) {
                  const std::array<JumpTableValueOccurrence, 2>
                      AnchorAlternatives = {
                          JumpTableValueOccurrence{
                              NdVar::address(ExpectedAnchor, Anchor.Size),
                              InvalidVA, -1, /*DefinedAtPoint=*/false},
                          JumpTableValueOccurrence{
                              NdVar::scalar(ExpectedAnchor, Anchor.Size),
                              InvalidVA, -1, /*DefinedAtPoint=*/false}};
                  auto AnchorQuery =
                      addQuery(Anchor, Op,
                               llvm::ArrayRef<JumpTableValueOccurrence>(
                                   AnchorAlternatives.data(),
                                   LinkedI386GOTAnchor ? 2 : 1));
                  if (!AnchorQuery)
                    return false;
                  QueryIndices[QueryCount++] = *AnchorQuery;
                } else {
                  continue;
                }
                if (!addPending(Op, State | TargetAnchored,
                                llvm::ArrayRef<size_t>(QueryIndices.data(),
                                                       QueryCount)))
                  return false;
              }
            }
            break;
          case NdOp::SELECT:
            if (Op.NumInputs >= 3 && lexicallyDerived(Op.Inputs[1], State) &&
                lexicallyDerived(Op.Inputs[2], State)) {
              std::array<size_t, 2> QueryIndices{};
              auto TrueQuery = addQuery(Op.Inputs[1], Op, *Alternatives);
              auto FalseQuery = addQuery(Op.Inputs[2], Op, *Alternatives);
              if (!TrueQuery || !FalseQuery)
                return false;
              QueryIndices = {*TrueQuery, *FalseQuery};
              if (!addPending(Op, State, QueryIndices))
                return false;
            }
            break;
          default:
            break;
          }
        }
        if (RestrictToLexicalTargetRegion)
          LexicalWrites.insert_or_assign({static_cast<uint8_t>(Op.Output.Space),
                                          Op.Output.Offset, Op.Output.Size},
                                         std::pair{Op.Addr, Op.Seq});
      }
    }

    if (Queries.empty()) {
      if (RestrictToLexicalTargetRegion) {
        Derived.erase(Derived.begin() + InitialDerivedCount, Derived.end());
        RestrictToLexicalTargetRegion = false;
        TransformCandidateIncomplete = false;
        continue;
      }
      TransformFixedPoint = true;
      break;
    }
    bool TransformQueriesComplete = true;
    std::vector<bool> QueryCompletion;
    const std::vector<bool> QueryResults = tableValuesMatchAtUses(
        Queries, &TransformQueriesComplete, &QueryCompletion, InvalidVA,
        nullptr, AggregateEvidenceBudget,
        limits::kMaxJumpTableRoleMatchEvidenceWork, nullptr, nullptr,
        RestrictToLexicalTargetRegion
            ? limits::kMaxJumpTableLargeExpressionRoleResolverDepth
            : limits::kMaxJumpTableExpandedResolverDepth,
        CertifiedEdgeOverrides, UseGroupContext, &QueryScope);
    // A missing result vector means the batch never ran.  Per-query depth
    // refusals are different: completed siblings remain evidence, and an
    // unresolved copy is simply not an occurrence.  The universal proof below
    // still has to succeed on its own.  While any candidate is unresolved, a
    // negative result of that proof stays incomplete so a missed occurrence
    // cannot permanently reject the branch.
    if (QueryResults.size() != Queries.size() ||
        QueryCompletion.size() != Queries.size()) {
      Complete = false;
      return false;
    }
    if (!TransformQueriesComplete)
      TransformCandidateIncomplete = true;
    bool Changed = false;
    for (const PendingTransform &P : Pending) {
      if (!consumeWork())
        return false;
      bool AllQueriesMatched = P.Op != nullptr;
      for (size_t I : P.QueryIndices) {
        if (!consumeWork())
          return false;
        if (I >= QueryResults.size() || I >= QueryCompletion.size() ||
            !QueryCompletion[I] || !QueryResults[I]) {
          AllQueriesMatched = false;
          break;
        }
      }
      if (!AllQueriesMatched)
        continue;
      const std::optional<bool> Already = alreadyDerived(*P.Op, P.ResultState);
      if (!Already)
        return false;
      if (*Already)
        continue;
      if (!ensureAppendCapacity(Derived) || !consumeWork())
        return false;
      Derived.push_back({{P.Op->Output, P.Op->Addr, P.Op->Seq,
                          /*DefinedAtPoint=*/true},
                         P.ResultState});
      Changed = true;
    }
    if (!Changed) {
      if (RestrictToLexicalTargetRegion) {
        Derived.erase(Derived.begin() + InitialDerivedCount, Derived.end());
        RestrictToLexicalTargetRegion = false;
        TransformCandidateIncomplete = false;
        continue;
      }
      TransformFixedPoint = true;
      break;
    }
    bool HasRequiredState = false;
    for (const DerivedOccurrence &D : Derived) {
      if (!consumeWork())
        return false;
      HasRequiredState |= D.State == RequiredState;
    }
    if (HasRequiredState) {
      // The final point-sensitive query below still proves that every path to
      // INDIR_BR comes from one of these exact occurrences.  Additional
      // speculative transforms cannot strengthen that universal proof.
      TransformFixedPoint = true;
      UsedLexicalTargetRegion = RestrictToLexicalTargetRegion;
      break;
    }
  }
  if (!TransformFixedPoint) {
    Complete = false;
    return false;
  }

  auto FinalAlternatives = alternativesFor(RequiredState);
  if (!FinalAlternatives || FinalAlternatives->empty())
    return false;
  const auto Address = jumpAddressUse(Rec.Ops, PointerSize, getInsnAlignment());
  const bool SignedCarrier =
      Address && hasMIPS32BitAddressIn64BitGPR(CurrentImg->Arch) &&
      ((Info.HasTargetBase && Info.IsRelative) ||
       (!Info.IsRelative && Info.IsSigned && Info.EntrySize == PointerSize &&
        CurrentImg->numbersAreAddresses())) &&
      Address->Value.Size == sizeof(uint64_t);
  if (!Address || (Address->Value.Size != PointerSize && !SignedCarrier))
    return false;
  for (const JumpTableValueOccurrence &Alternative : *FinalAlternatives) {
    if (!consumeWork())
      return false;
    if (Alternative.Value.Size != PointerSize)
      return false;
  }

  // FinalQueries and its one JumpTableValueQuery own five vector objects in
  // total.  The alternatives buffer transfers from FinalAlternatives, so only
  // fixed lifetimes, the retained query element, and outer capacity are new.
  if (!consumeWork(11))
    return false;
  std::vector<JumpTableValueQuery> FinalQueries;
  if (!ensureAppendCapacity(FinalQueries))
    return false;
  JumpTableValueQuery FinalQuery;
  FinalQuery.Candidate = Address->Value;
  FinalQuery.AllowSignExtension = SignedCarrier;
  FinalQuery.UseAddr = Address->Addr;
  FinalQuery.UseSeq = Address->Seq;
  FinalQuery.UseDefinedAlternativesAsOccurrenceRoots =
      UsedLexicalTargetRegion || UseDefinedAlternativesAsRoots;
  FinalQuery.AllowPrivateFrameMemoryAcrossCalls =
      I386GOTOFFPrivateFrameModelAuthenticated || LinkedI386GOTAnchor;
  FinalQuery.Alternatives = std::move(*FinalAlternatives);
  FinalQueries.push_back(std::move(FinalQuery));
  bool FinalQueryComplete = true;
  const std::vector<bool> Final = tableValuesMatchAtUses(
      FinalQueries, &FinalQueryComplete, nullptr, InvalidVA, nullptr,
      AggregateEvidenceBudget, limits::kMaxJumpTableRoleMatchEvidenceWork,
      nullptr, nullptr, limits::kMaxJumpTableExpandedResolverDepth,
      CertifiedEdgeOverrides, UseGroupContext, &QueryScope);
  if (!FinalQueryComplete || Final.size() != FinalQueries.size()) {
    Complete = false;
    return false;
  }
  if (!Final.empty() && Final.front())
    return true;
  if (TransformCandidateIncomplete) {
    Complete = false;
    return false;
  }
  return false;
}

bool CFGBuilder::tableLoadAddressesMatchRole(
    JumpTableInfo &Info, size_t *AggregateEvidenceBudget,
    bool *AnalysisComplete, bool UseDefinedAlternativesAsRoots,
    const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides,
    bool *DomainInputsChanged, bool UseGroupContext) const {
  if (UseGroupContext && GuardedGroupProofContext)
    CertifiedEdgeOverrides = &GuardedGroupProofContext->Edges;
  if (AnalysisComplete)
    *AnalysisComplete = false;
  if (DomainInputsChanged)
    *DomainInputsChanged = false;
  bool DomainChanged = false;
  RequestedCompleteJumpTableProof = true;
  if (!JumpTableProofContextComplete || !CurrentImg)
    return false;

  bool Complete = true;
  struct CompletionPublisher {
    bool *Output;
    const bool &Complete;
    ~CompletionPublisher() {
      if (Output)
        *Output = Complete;
    }
  } PublishCompletion{AnalysisComplete, Complete};
  if (Info.LoadRoles.empty())
    return false;

  ResolverQueryScope QueryScope(*this);

  auto consumeWork = [&](size_t Amount = 1) {
    if (!consumeResolverGraphWork(AggregateEvidenceBudget, Amount)) {
      Complete = false;
      return false;
    }
    return true;
  };
  auto consumeProduct = [&](size_t Count, size_t Cost) {
    if (AggregateEvidenceBudget && Count != 0 &&
        Cost > std::numeric_limits<size_t>::max() / Count) {
      *AggregateEvidenceBudget = 0;
      Complete = false;
      return false;
    }
    return consumeWork(Count * Cost);
  };
  auto consumeExecutableOwnerQuery = [&]() {
    return consumeWork(4) && consumeProduct(CurrentImg->Segments.size(), 14) &&
           consumeProduct(CurrentImg->Sections.size(), 24) &&
           consumeProduct(CurrentImg->Imports.size(), 2) &&
           consumeProduct(CurrentImg->ImportStubRanges.size(), 4) &&
           consumeProduct(
               2, orderedSetLookupWork(CurrentImg->ImportStubIndices.size())) &&
           consumeProduct(2, orderedSetLookupWork(
                                 CurrentImg->RuntimeFunctionAddrs.size())) &&
           consumeWork(orderedSetLookupWork(
               CurrentImg->VerifiedFunctionEntries.size())) &&
           consumeProduct(CurrentImg->KnownCodeRanges.size(), 2) &&
           consumeProduct(CurrentImg->Symbols.size(), 6);
  };
  auto consumeObjectDataQuery = [&]() {
    return consumeProduct(CurrentImg->Segments.size(), 8) &&
           consumeProduct(CurrentImg->Sections.size(), 8);
  };
  auto consumeRelocatedOwnerQuery = [&]() {
    return consumeProduct(CurrentImg->Segments.size(), 3) &&
           consumeProduct(CurrentImg->Sections.size(), 3) &&
           consumeExecutableOwnerQuery() && consumeExecutableOwnerQuery();
  };
  auto consumeImmutableDataSpanQuery = [&]() {
    return consumeProduct(CurrentImg->Segments.size(), 38) &&
           consumeProduct(CurrentImg->Sections.size(), 36) &&
           consumeExecutableOwnerQuery() && consumeExecutableOwnerQuery();
  };
  auto chargeInsnInventoryScan = [&](size_t OperationWork = 1) {
    if (!consumeWork(Insns.size()))
      return false;
    for (const auto &[Addr, Rec] : Insns) {
      (void)Addr;
      if (!consumeProduct(Rec.Ops.size(), OperationWork))
        return false;
    }
    return true;
  };
  auto ensureAppendCapacity = [&](auto &Values, size_t Additional = 1) {
    const size_t Max = std::numeric_limits<size_t>::max();
    if (Additional > Max - Values.size()) {
      if (AggregateEvidenceBudget)
        *AggregateEvidenceBudget = 0;
      Complete = false;
      return false;
    }
    const size_t Required = Values.size() + Additional;
    if (Required <= Values.capacity())
      return true;
    const size_t Doubled =
        Values.capacity() == 0
            ? size_t{1}
            : (Values.capacity() > Max / 2 ? Max : Values.capacity() * 2);
    const size_t NewCapacity = std::max(Required, Doubled);
    if (NewCapacity == Max) {
      if (AggregateEvidenceBudget)
        *AggregateEvidenceBudget = 0;
      Complete = false;
      return false;
    }
    if (!consumeProduct(NewCapacity, 2) || !consumeWork(Values.size()))
      return false;
    Values.reserve(NewCapacity);
    return true;
  };
  auto consumeSortWork = [&](size_t Count, size_t ComparisonWork = 1) {
    size_t Levels = 0;
    for (size_t Width = Count; Width > 1; Width = Width / 2 + Width % 2)
      ++Levels;
    const size_t Max = std::numeric_limits<size_t>::max();
    if (ComparisonWork != 0 && Levels > (Max - 3) / ComparisonWork) {
      if (AggregateEvidenceBudget)
        *AggregateEvidenceBudget = 0;
      Complete = false;
      return false;
    }
    return consumeProduct(Count, Levels * ComparisonWork + 3);
  };

  // The role proof refines occurrence metadata.  Work only on prepaid local
  // copies and publish them after every graph/value/address certificate has
  // succeeded; exhaustion must not leave a reachable-role prefix or a cleared
  // composite selector in the caller's candidate.
  if (!consumeProduct(Info.LoadRoles.size(), 3) || !consumeWork(2))
    return false;
  for (const JumpTableLoadRole &Role : Info.LoadRoles) {
    if (!consumeWork() || !consumeProduct(Role.AllowedBases.size(), 3) ||
        !consumeProduct(Role.Indices.size(), 3) ||
        !consumeProduct(Role.FrameStorage.Initializers.size(), 3) ||
        !consumeWork(6))
      return false;
    for (const JumpTableFrameInitializerChunk &Initializer :
         Role.FrameStorage.Initializers)
      if (!consumeWork() ||
          !consumeProduct(Initializer.StaticSources.size(), 3) ||
          !consumeWork(2))
        return false;
  }
  if (!consumeProduct(Info.TargetLoads.size(), 3) ||
      !consumeProduct(Info.IndexValueAlternatives.size(), 3) || !consumeWork(4))
    return false;
  std::vector<JumpTableLoadRole> WorkingLoadRoles = Info.LoadRoles;
  std::vector<JumpTableValueOccurrence> WorkingTargetLoads = Info.TargetLoads;
  std::vector<JumpTableValueOccurrence> WorkingIndexValueAlternatives =
      Info.IndexValueAlternatives;
  NdVar WorkingIndexValueAtUse = Info.IndexValueAtUse;
  va_t WorkingIndexUseAddr = Info.IndexUseAddr;
  int WorkingIndexUseSeq = Info.IndexUseSeq;
  bool WorkingIndexValueDefinedAtUse = Info.IndexValueDefinedAtUse;
  va_t WorkingTableLoadAddr = Info.TableLoadAddr;
  int WorkingTableLoadSeq = Info.TableLoadSeq;

  // A shared -O0 computed-goto dispatch is discovered in two monotone CFG
  // rounds.  Before its table edges are published, only the entry goto site's
  // LOAD is reachable; the LOADs in label blocks become reachable after those
  // labels are installed as successors.  Requiring every lexically discovered
  // role in the bootstrap round creates a circular proof obligation.  Keep
  // only roles present in this candidate's current proof graph.  The next
  // multi-stage round rediscovers all roles and revalidates them after the new
  // edges are present, so an invalid case-path role cannot survive the fixed
  // point.  Composite tables are indivisible and retain their dedicated all-
  // role proof.
  if (!Info.TwoLevelIndex && !Info.TwoTableSelect &&
      WorkingLoadRoles.size() > 1) {
    std::vector<ResolverInsnSnapshot> Snapshot;
    if (CertifiedEdgeOverrides &&
        !consumeProduct(Insns.size(),
                        orderedSetLookupWork(CertifiedEdgeOverrides->size())))
      return false;
    if (!copyResolverInsnSnapshots(
            Insns, Snapshot,
            [&](va_t Addr, const auto &Rec) -> const std::vector<va_t> & {
              if (CertifiedEdgeOverrides) {
                const auto Override = CertifiedEdgeOverrides->find(Addr);
                if (Override != CertifiedEdgeOverrides->end())
                  return Override->second;
              }
              return Rec.JumpTableTargets;
            },
            [&](size_t Amount) { return consumeWork(Amount); }))
      return false;
    const std::set<va_t> &ProofRoots =
        UseGroupContext && GuardedGroupProofContext
            ? GuardedGroupProofContext->Roots
            : (ActiveJumpTableProofRoots ? *ActiveJumpTableProofRoots
                                         : PersistentCFGRoots);
    bool GraphComplete = false;
    const ResolverFlowGraph Graph = buildResolverFlowGraph(
        Snapshot, BlockStarts, ProofRoots, DiscoveredCodeRefSources,
        [&](va_t Address, const std::set<va_t> *ActiveOwners) {
          return resolvedJumpTableOwnsStorageAddress(Address, ActiveOwners,
                                                     AggregateEvidenceBudget);
        },
        AggregateEvidenceBudget, &GraphComplete);
    if (!GraphComplete) {
      Complete = false;
      return false;
    }
    constexpr size_t ProofPointKeyWork = 2;
    if (!consumeProduct(WorkingLoadRoles.size(),
                        ProofPointKeyWork *
                            orderedSetLookupWork(Graph.PointToOp.size())))
      return false;
    auto IsReachable = [&](const JumpTableValueOccurrence &Occurrence) {
      return Occurrence.Addr != InvalidVA && Occurrence.Seq >= 0 &&
             Graph.findPoint({Occurrence.Addr, Occurrence.Seq}).has_value();
    };

    std::vector<JumpTableLoadRole> ReachableRoles;
    if (!consumeProduct(WorkingLoadRoles.size(), 2) || !consumeWork(2))
      return false;
    ReachableRoles.reserve(WorkingLoadRoles.size());
    for (const JumpTableLoadRole &Role : WorkingLoadRoles) {
      if (!consumeWork())
        return false;
      if (IsReachable(Role.Load)) {
        if (!consumeWork() || !consumeProduct(Role.AllowedBases.size(), 3) ||
            !consumeProduct(Role.Indices.size(), 3) ||
            !consumeProduct(Role.FrameStorage.Initializers.size(), 3) ||
            !consumeWork(6))
          return false;
        for (const JumpTableFrameInitializerChunk &Initializer :
             Role.FrameStorage.Initializers)
          if (!consumeWork() ||
              !consumeProduct(Initializer.StaticSources.size(), 3) ||
              !consumeWork(2))
            return false;
        ReachableRoles.push_back(Role);
      }
    }
    if (ReachableRoles.empty())
      return false;

    if (ReachableRoles.size() != WorkingLoadRoles.size()) {
      DomainChanged = true;
      WorkingLoadRoles = std::move(ReachableRoles);
      std::set<std::pair<va_t, int>> ReachableLoads;
      std::vector<JumpTableValueOccurrence> ReachableIndices;
      size_t ReachableIndexUpperBound = 0;
      for (const JumpTableLoadRole &Role : WorkingLoadRoles) {
        if (!consumeWork() ||
            Role.Indices.size() >
                std::numeric_limits<size_t>::max() - ReachableIndexUpperBound) {
          if (AggregateEvidenceBudget)
            *AggregateEvidenceBudget = 0;
          Complete = false;
          return false;
        }
        ReachableIndexUpperBound += Role.Indices.size();
      }
      if (!consumeProduct(ReachableIndexUpperBound, 2) || !consumeWork(2))
        return false;
      ReachableIndices.reserve(ReachableIndexUpperBound);
      for (const JumpTableLoadRole &Role : WorkingLoadRoles) {
        if (!consumeWork() || !consumeWork(Role.Indices.size()))
          return false;
        if (!consumeProduct(ProofPointKeyWork,
                            orderedSetLookupWork(ReachableLoads.size())) ||
            !consumeWork(ProofPointKeyWork * 2 + 3))
          return false;
        ReachableLoads.emplace(Role.Load.Addr, Role.Load.Seq);
        for (const JumpTableValueOccurrence &Index : Role.Indices) {
          if (!consumeProduct(ReachableIndices.size(), 8))
            return false;
          if (std::find(ReachableIndices.begin(), ReachableIndices.end(),
                        Index) == ReachableIndices.end()) {
            if (!consumeWork())
              return false;
            ReachableIndices.push_back(Index);
          }
        }
      }
      if (!consumeWork(WorkingTargetLoads.size()) ||
          !consumeWork(WorkingTargetLoads.size()) ||
          !consumeProduct(WorkingTargetLoads.size(),
                          ProofPointKeyWork *
                              orderedSetLookupWork(ReachableLoads.size())))
        return false;
      WorkingTargetLoads.erase(
          std::remove_if(WorkingTargetLoads.begin(), WorkingTargetLoads.end(),
                         [&](const JumpTableValueOccurrence &Load) {
                           return !ReachableLoads.count({Load.Addr, Load.Seq});
                         }),
          WorkingTargetLoads.end());
      if (WorkingTargetLoads.empty() || ReachableIndices.empty())
        return false;
      WorkingIndexValueAlternatives = std::move(ReachableIndices);
      const JumpTableValueOccurrence &Index =
          WorkingIndexValueAlternatives.front();
      WorkingIndexValueAtUse = Index.Value;
      WorkingIndexUseAddr = Index.Addr;
      WorkingIndexUseSeq = Index.Seq;
      WorkingIndexValueDefinedAtUse = Index.DefinedAtPoint;
      WorkingTableLoadAddr = WorkingLoadRoles.front().Load.Addr;
      WorkingTableLoadSeq = WorkingLoadRoles.front().Load.Seq;
    }
  }

  auto sameVar = [](const NdVar &A, const NdVar &B) {
    return A.Space == B.Space && A.Offset == B.Offset && A.Size == B.Size;
  };
  auto occurrenceFor = [](const LowOp &Op) {
    return JumpTableValueOccurrence{Op.Output, Op.Addr, Op.Seq,
                                    /*DefinedAtPoint=*/true};
  };
  const uint16_t GuestPointerSize = CurrentImg->getPointerSize();
  auto guestAddressView = [&](const NdVar &Value) {
    NdVar View = Value;
    if ((View.isReg() || View.isTemp()) && GuestPointerSize != 0 &&
        View.Size > GuestPointerSize)
      View.Size = GuestPointerSize;
    return View;
  };
  auto producesCanonicalBoolean = [](NdOp Opcode) {
    switch (Opcode) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_SLESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_CARRY:
    case NdOp::INT_SOVF:
    case NdOp::INT_SBOR:
    case NdOp::BOOL_NOT:
    case NdOp::FLOAT_EQUAL:
    case NdOp::FLOAT_NOTEQUAL:
    case NdOp::FLOAT_LESS:
    case NdOp::FLOAT_LESSEQUAL:
    case NdOp::FLOAT_ISNAN:
      return true;
    default:
      return false;
    }
  };

  // INT_NEG2 yields an all-zero/all-one selection mask only when its input is
  // a canonical boolean.  Merely proving that the complementary INT_NOT uses
  // the same input is insufficient: for an arbitrary integer C, -C and ~(-C)
  // splice two base addresses bitwise and can form a third pointer.  Name all
  // exact boolean-producing occurrences up front; the batch reaching-value
  // query below then proves the mask input comes from one of them on every
  // feasible path.  A widening COPY/ZEXT remains boolean, sign extension or
  // truncation does not.
  if (!consumeWork(WorkingLoadRoles.size()))
    return false;
  const bool NeedsBooleanAlternatives = std::any_of(
      WorkingLoadRoles.begin(), WorkingLoadRoles.end(),
      [](const JumpTableLoadRole &Role) { return Role.HasBaseMaskBlend; });
  std::vector<JumpTableValueOccurrence> BooleanAlternatives;
  std::vector<const LowOp *> BooleanCombiners;
  if (!consumeWork(4))
    return false;
  if (NeedsBooleanAlternatives) {
    if (!chargeInsnInventoryScan(/*OperationWork=*/11))
      return false;
    for (const auto &[Addr, Insn] : Insns) {
      (void)Addr;
      if (Insn.IsInstructionGuard)
        continue;
      for (const LowOp &Op : Insn.Ops) {
        if (Op.Output.Size == 0)
          continue;
        const bool IsAndOne =
            Op.Opcode == NdOp::INT_AND && Op.NumInputs >= 2 &&
            ((Op.Inputs[0].isConst() && Op.Inputs[0].Offset == 1) ||
             (Op.Inputs[1].isConst() && Op.Inputs[1].Offset == 1));
        if (producesCanonicalBoolean(Op.Opcode) || IsAndOne) {
          if (!ensureAppendCapacity(BooleanAlternatives) || !consumeWork())
            return false;
          BooleanAlternatives.push_back(occurrenceFor(Op));
        } else if ((Op.Opcode == NdOp::BOOL_AND || Op.Opcode == NdOp::BOOL_OR ||
                    Op.Opcode == NdOp::BOOL_XOR) &&
                   Op.NumInputs >= 2) {
          if (!ensureAppendCapacity(BooleanCombiners) || !consumeWork())
            return false;
          BooleanCombiners.push_back(&Op);
        }
      }
    }
  }

  const size_t MaxProofQueries =
      AggregateEvidenceBudget ? limits::kMaxJumpTableRoleMatchEvidenceWork
                              : limits::kMaxJumpTableEntries;
  // A linked i386 image computes its GOT address from a get-PC value and a
  // scalar GOTPC immediate, so that exact base carries no address provenance.
  // Like the GOT model of an object, a table read through it may reload it
  // from a private frame spill that calls and foreign stores cannot reach.
  const std::optional<va_t> LinkedI386GOT =
      CurrentImg->linkedI386GlobalOffsetTable();
  if (LinkedI386GOT && !consumeWork(Info.LoadRoles.size()))
    return false;
  const bool LinkedI386GOTBase =
      LinkedI386GOT &&
      std::any_of(
          Info.LoadRoles.begin(), Info.LoadRoles.end(), [&](const auto &Role) {
            return Role.DisplacedAddress.ExpectedRuntimeBase == *LinkedI386GOT;
          });
  auto pushQuery = [&](std::vector<JumpTableValueQuery> &Queries,
                       const NdVar &Candidate, const LowOp &Use,
                       llvm::ArrayRef<JumpTableValueOccurrence> Alternatives,
                       bool AllowZeroExtension = false,
                       bool AllowSignExtension =
                           false) -> std::optional<size_t> {
    if (Queries.size() >= MaxProofQueries) {
      Complete = false;
      return std::nullopt;
    }
    if (!ensureAppendCapacity(Queries) || !consumeWork() ||
        !consumeProduct(Alternatives.size(), 3) || !consumeWork(8))
      return std::nullopt;
    const size_t Index = Queries.size();
    JumpTableValueQuery Query;
    Query.Candidate = Candidate;
    Query.UseAddr = Use.Addr;
    Query.UseSeq = Use.Seq;
    Query.UseDefinedAlternativesAsOccurrenceRoots =
        UseDefinedAlternativesAsRoots;
    Query.AllowPrivateFrameMemoryAcrossCalls =
        I386GOTOFFPrivateFrameModelAuthenticated || LinkedI386GOTBase;
    Query.Alternatives.reserve(Alternatives.size());
    Query.Alternatives.insert(Query.Alternatives.end(), Alternatives.begin(),
                              Alternatives.end());
    Query.AllowZeroExtension = AllowZeroExtension;
    Query.AllowSignExtension = AllowSignExtension;
    Queries.push_back(std::move(Query));
    return Index;
  };

  // BOOL_AND/OR/XOR are bitwise in the production emitter.  They preserve a
  // canonical boolean domain only when every input is already canonical, so
  // grow their output set with an occurrence-sensitive must fixed point rather
  // than trusting the opcode name.  COPY/ZEXT/SELECT/CFG merges are handled by
  // the shared reaching-value matcher itself.
  std::set<std::pair<va_t, int>> ProvenBooleanCombiners;
  bool BooleanFixedPoint = BooleanCombiners.empty();
  for (unsigned Round = 0;
       Round < limits::kMaxQuasiCopyDepth && !BooleanCombiners.empty();
       ++Round) {
    struct PendingBoolean {
      const LowOp *Op = nullptr;
      std::vector<size_t> QueryIndices;
    };
    std::vector<JumpTableValueQuery> Queries;
    std::vector<PendingBoolean> Pending;
    if (!consumeWork(4))
      return false;
    for (const LowOp *Op : BooleanCombiners) {
      if (!consumeWork())
        return false;
      if (!Op)
        continue;
      constexpr size_t BooleanCombinerKeyWork = 2;
      if (!consumeProduct(BooleanCombinerKeyWork,
                          orderedSetLookupWork(ProvenBooleanCombiners.size())))
        return false;
      if (ProvenBooleanCombiners.count({Op->Addr, Op->Seq}))
        continue;
      if (!consumeWork(2))
        return false;
      PendingBoolean Candidate{Op, {}};
      bool InputsCanBeBoolean = true;
      for (unsigned I = 0; I < 2; ++I) {
        const NdVar &Input = Op->Inputs[I];
        if (Input.isConst()) {
          if (Input.Offset > 1)
            InputsCanBeBoolean = false;
          continue;
        }
        if (BooleanAlternatives.empty()) {
          InputsCanBeBoolean = false;
          continue;
        }
        auto Query = pushQuery(Queries, Input, *Op, BooleanAlternatives,
                               /*AllowZeroExtension=*/true,
                               /*AllowSignExtension=*/false);
        if (!Query || !ensureAppendCapacity(Candidate.QueryIndices) ||
            !consumeWork())
          return false;
        Candidate.QueryIndices.push_back(*Query);
      }
      if (InputsCanBeBoolean) {
        if (!ensureAppendCapacity(Pending) || !consumeWork())
          return false;
        Pending.push_back(std::move(Candidate));
      }
    }
    bool QueriesComplete = true;
    std::vector<bool> Results;
    if (!Queries.empty()) {
      Results = tableValuesMatchAtUses(
          Queries, &QueriesComplete, nullptr, InvalidVA, nullptr,
          AggregateEvidenceBudget, limits::kMaxJumpTableRoleMatchEvidenceWork,
          nullptr, nullptr, limits::kMaxJumpTableExpandedResolverDepth,
          CertifiedEdgeOverrides, UseGroupContext, &QueryScope);
      if (!QueriesComplete || Results.size() != Queries.size()) {
        Complete = false;
        return false;
      }
    }
    bool Changed = false;
    for (const PendingBoolean &Candidate : Pending) {
      bool AllInputsMatch = Candidate.Op != nullptr;
      for (size_t I : Candidate.QueryIndices) {
        if (!consumeWork())
          return false;
        if (I >= Results.size() || !Results[I]) {
          AllInputsMatch = false;
          break;
        }
      }
      if (!AllInputsMatch)
        continue;
      constexpr size_t BooleanCombinerKeyWork = 2;
      if (!consumeProduct(
              BooleanCombinerKeyWork,
              orderedSetLookupWork(ProvenBooleanCombiners.size())) ||
          !consumeWork(BooleanCombinerKeyWork * 2 + 2))
        return false;
      ProvenBooleanCombiners.insert({Candidate.Op->Addr, Candidate.Op->Seq});
      if (!ensureAppendCapacity(BooleanAlternatives) || !consumeWork())
        return false;
      BooleanAlternatives.push_back(occurrenceFor(*Candidate.Op));
      Changed = true;
    }
    if (!Changed) {
      BooleanFixedPoint = true;
      break;
    }
  }
  if (!BooleanFixedPoint) {
    Complete = false;
    return false;
  }

  struct RoleState {
    JumpTableLoadRole *Role = nullptr;
    const LowOp *Load = nullptr;
    const LowOp *Select = nullptr;
    const LowOp *Blend = nullptr;
    const LowOp *PositiveAnd = nullptr;
    const LowOp *NegativeAnd = nullptr;
    const LowOp *PositiveMask = nullptr;
    const LowOp *NegativeMask = nullptr;
    std::vector<size_t> SelectQueries;
    std::vector<JumpTableValueOccurrence> DynamicAlternatives;
    bool OriginalCheckedAddress = false;
  };
  std::vector<RoleState> Roles;
  if (!consumeWork(2) || !consumeProduct(WorkingLoadRoles.size(), 2))
    return false;
  Roles.reserve(WorkingLoadRoles.size());
  for (JumpTableLoadRole &Role : WorkingLoadRoles) {
    if (!consumeWork())
      return false;
    if (Role.LoadWidth == 0 || Role.AddressScale == 0 ||
        Role.AllowedBases.empty() || Role.Indices.empty() ||
        Role.Load.Addr == InvalidVA || Role.Load.Seq < 0 ||
        !Role.Load.DefinedAtPoint)
      return false;
    const LowOp *Load = nullptr;
    const LowOp *Select = nullptr;
    const LowOp *Blend = nullptr;
    const LowOp *PositiveAnd = nullptr;
    const LowOp *NegativeAnd = nullptr;
    const LowOp *PositiveMask = nullptr;
    const LowOp *NegativeMask = nullptr;
    if (!chargeInsnInventoryScan(/*OperationWork=*/23))
      return false;
    for (const auto &[Addr, Insn] : Insns) {
      (void)Addr;
      for (const LowOp &Op : Insn.Ops) {
        if ((Op.Opcode == NdOp::LOAD || originalAArch64TableLoad(Op)) &&
            Op.Addr == Role.Load.Addr && Op.Seq == Role.Load.Seq &&
            sameVar(Op.Output, Role.Load.Value))
          Load = &Op;
        if (Role.HasBaseSelect && Op.Opcode == NdOp::SELECT &&
            Op.Addr == Role.SelectedBase.Addr &&
            Op.Seq == Role.SelectedBase.Seq &&
            sameVar(Op.Output, Role.SelectedBase.Value))
          Select = &Op;
        if (Role.HasBaseMaskBlend && Op.Opcode == NdOp::INT_OR &&
            Op.Addr == Role.SelectedBase.Addr &&
            Op.Seq == Role.SelectedBase.Seq &&
            sameVar(Op.Output, Role.SelectedBase.Value))
          Blend = &Op;
        if (Role.HasBaseMaskBlend && Op.Opcode == NdOp::INT_AND &&
            Op.Addr == Role.PositiveBlendArm.Addr &&
            Op.Seq == Role.PositiveBlendArm.Seq &&
            sameVar(Op.Output, Role.PositiveBlendArm.Value))
          PositiveAnd = &Op;
        if (Role.HasBaseMaskBlend && Op.Opcode == NdOp::INT_AND &&
            Op.Addr == Role.NegativeBlendArm.Addr &&
            Op.Seq == Role.NegativeBlendArm.Seq &&
            sameVar(Op.Output, Role.NegativeBlendArm.Value))
          NegativeAnd = &Op;
        if (Role.HasBaseMaskBlend && Op.Opcode == NdOp::INT_NEG2 &&
            Op.Addr == Role.PositiveMask.Addr &&
            Op.Seq == Role.PositiveMask.Seq &&
            sameVar(Op.Output, Role.PositiveMask.Value))
          PositiveMask = &Op;
        if (Role.HasBaseMaskBlend && Op.Opcode == NdOp::INT_NOT &&
            Op.Addr == Role.NegativeMask.Addr &&
            Op.Seq == Role.NegativeMask.Seq &&
            sameVar(Op.Output, Role.NegativeMask.Value))
          NegativeMask = &Op;
      }
    }
    if (!Load || Load->NumInputs < 1 || Load->Output.Size != Role.LoadWidth)
      return false;
    const NdVar &LoadAddress = Load->Inputs[Load->NumInputs >= 2 ? 1 : 0];
    const JumpTableFrameStorageRole &FrameStorage = Role.FrameStorage;
    const bool HasFrameStorage = FrameStorage.RuntimeBase.Use.Value.Size != 0;
    const JumpTableDisplacedAddressRole &Displaced = Role.DisplacedAddress;
    const bool HasDisplacedAddress = Displaced.RuntimeBaseUse.Value.Size != 0;
    if (HasFrameStorage && HasDisplacedAddress)
      return false;
    if (HasFrameStorage) {
      if (FrameStorage.RuntimeBase.Use.DefinedAtPoint ||
          FrameStorage.RuntimeBase.Use.Addr == InvalidVA ||
          FrameStorage.RuntimeBase.Use.Seq < 0 ||
          !FrameStorage.CompleteAddress.DefinedAtPoint ||
          FrameStorage.CompleteAddress.Addr == InvalidVA ||
          FrameStorage.CompleteAddress.Seq < 0 ||
          FrameStorage.Initializers.empty() ||
          guestAddressView(FrameStorage.CompleteAddress.Value).Size !=
              guestAddressView(LoadAddress).Size)
        return false;
      for (const JumpTableFrameInitializerChunk &Initializer :
           FrameStorage.Initializers) {
        if (!consumeWork())
          return false;
        if (Initializer.Destination.Use.Value.Size == 0 ||
            Initializer.Destination.Use.DefinedAtPoint ||
            Initializer.Destination.Use.Addr == InvalidVA ||
            Initializer.Destination.Use.Seq < 0 ||
            Initializer.Writer.Addr == InvalidVA ||
            Initializer.Writer.Seq < 0 || Initializer.ByteCount == 0)
          return false;
      }
    } else if (FrameStorage.CompleteAddress.Value.Size != 0 ||
               !FrameStorage.Initializers.empty()) {
      return false;
    }
    if (HasDisplacedAddress) {
      if (Displaced.RuntimeBaseUse.DefinedAtPoint ||
          Displaced.RuntimeBaseUse.Addr == InvalidVA ||
          Displaced.RuntimeBaseUse.Seq < 0 ||
          Displaced.RuntimeBaseUse.Value.Size != CurrentImg->getPointerSize() ||
          !Displaced.CompleteAddress.DefinedAtPoint ||
          Displaced.CompleteAddress.Addr == InvalidVA ||
          Displaced.CompleteAddress.Seq < 0 ||
          guestAddressView(Displaced.CompleteAddress.Value).Size !=
              guestAddressView(LoadAddress).Size ||
          Displaced.ExpectedRuntimeBase == InvalidVA ||
          Displaced.ByteAddend == 0 || Role.AllowedBases.size() != 1 ||
          Role.HasBaseSelect || Role.HasBaseMaskBlend)
        return false;
    } else if (Displaced.CompleteAddress.Value.Size != 0 ||
               Displaced.ExpectedRuntimeBase != InvalidVA ||
               Displaced.ByteAddend != 0) {
      return false;
    }
    if (Role.HasBaseSelect && Role.HasBaseMaskBlend)
      return false;
    if (Role.HasBaseSelect) {
      if (!consumeWork(Role.AllowedBases.size()) ||
          !consumeWork(Role.AllowedBases.size()))
        return false;
      if (!Select || Select->NumInputs < 3 ||
          !Role.SelectedBase.DefinedAtPoint ||
          Role.SelectCondition.DefinedAtPoint ||
          Role.SelectCondition.Addr != Select->Addr ||
          Role.SelectCondition.Seq != Select->Seq ||
          !sameVar(Role.SelectCondition.Value, Select->Inputs[0]) ||
          Role.TrueBase == Role.FalseBase ||
          std::find(Role.AllowedBases.begin(), Role.AllowedBases.end(),
                    Role.TrueBase) == Role.AllowedBases.end() ||
          std::find(Role.AllowedBases.begin(), Role.AllowedBases.end(),
                    Role.FalseBase) == Role.AllowedBases.end())
        return false;
    } else if (Role.HasBaseMaskBlend) {
      if (!Blend || !PositiveAnd || !NegativeAnd || !PositiveMask ||
          !NegativeMask || Blend->NumInputs < 2 || PositiveAnd->NumInputs < 2 ||
          NegativeAnd->NumInputs < 2 || PositiveMask->NumInputs < 1 ||
          NegativeMask->NumInputs < 1 || Role.PositiveBlendInputSide > 1 ||
          Role.PositiveBaseInputSide > 1 || Role.NegativeBaseInputSide > 1 ||
          !Role.SelectedBase.DefinedAtPoint ||
          !Role.PositiveBlendArm.DefinedAtPoint ||
          !Role.NegativeBlendArm.DefinedAtPoint ||
          !Role.PositiveMask.DefinedAtPoint ||
          !Role.NegativeMask.DefinedAtPoint ||
          Role.SelectCondition.DefinedAtPoint ||
          Role.SelectCondition.Addr != PositiveMask->Addr ||
          Role.SelectCondition.Seq != PositiveMask->Seq ||
          !sameVar(Role.SelectCondition.Value, PositiveMask->Inputs[0]) ||
          Role.TrueBase == Role.FalseBase)
        return false;
    }
    if ((Role.HasBaseSelect || Role.HasBaseMaskBlend) && Info.TwoTableSelect &&
        Info.TwoTableHiPositive != (Role.TrueBase > Role.FalseBase))
      return false;
    if (!ensureAppendCapacity(Roles) || !consumeWork(5))
      return false;
    Roles.push_back({&Role,
                     Load,
                     Select,
                     Blend,
                     PositiveAnd,
                     NegativeAnd,
                     PositiveMask,
                     NegativeMask,
                     {},
                     {}});
    if (originalAArch64TableLoad(*Load)) {
      if (Role.IsLiteralCoordinate || Role.HasBaseMaskBlend ||
          HasFrameStorage || HasDisplacedAddress ||
          Role.AddressScale != originalAArch64TableLoad(*Load)->accessBytes())
        return false;
      uint32_t Capacity = Info.PhysicalCapacity ? Info.PhysicalCapacity
                                                : limits::kMaxJumpTableEntries;
      if (Role.HasBaseSelect) {
        // The load selects between two tables and has no address ADD: its own
        // index operand is the composite selector's dynamic coordinate.  Each
        // table owns its own run; the merged capacity is not one table's.
        const auto &Ranges = Info.StorageRanges;
        if (!Info.TwoTableSelect || Role.AllowedBases.size() != 2 ||
            Ranges.size() != 2 || Ranges[0].PhysicalSlotCount == 0 ||
            Ranges[0].PhysicalSlotCount != Ranges[1].PhysicalSlotCount ||
            Ranges[0].PhysicalSlotCount > limits::kMaxJumpTableEntries ||
            std::min(Role.TrueBase, Role.FalseBase) != Ranges[0].BaseAddr ||
            std::max(Role.TrueBase, Role.FalseBase) != Ranges[1].BaseAddr ||
            Role.AddressIndex.DefinedAtPoint ||
            Role.AddressIndex.Addr != Load->Addr ||
            Role.AddressIndex.Seq != Load->Seq ||
            !sameVar(Role.AddressIndex.Value,
                     Load->Inputs[kAddressMemoryIndexOperand + 1]))
          return false;
        Capacity = static_cast<uint32_t>(Ranges[0].PhysicalSlotCount);
      } else if (Role.AllowedBases.size() != 1 ||
                 Role.AddressIndex.Value.Size) {
        return false;
      }
      bool AddressComplete = false;
      if (!aarch64OriginalTableLoadMatches(
              *Load, Role, Capacity, AggregateEvidenceBudget, AddressComplete,
              &QueryScope, CertifiedEdgeOverrides, UseGroupContext)) {
        Complete &= AddressComplete;
        return false;
      }
      Roles.back().OriginalCheckedAddress = true;
    }
  }

  auto baseAlternatives = [&](const std::vector<va_t> &Bases, uint16_t Size)
      -> std::optional<std::vector<JumpTableValueOccurrence>> {
    std::vector<JumpTableValueOccurrence> Alternatives;
    // One pass inspects the authenticated owners and one retained occurrence
    // is allocated for each of them.
    if (!consumeProduct(Bases.size(), 3) || !consumeWork(2))
      return std::nullopt;
    Alternatives.reserve(Bases.size());
    for (va_t Base : Bases)
      Alternatives.push_back({NdVar::address(Base, Size), InvalidVA, -1,
                              /*DefinedAtPoint=*/false});
    return Alternatives;
  };
  auto pushBaseQuery =
      [&](std::vector<JumpTableValueQuery> &Queries, const NdVar &Candidate,
          const LowOp &Use, const std::vector<va_t> &Bases, uint16_t Size,
          bool AllowZeroExtension = false,
          bool AllowSignExtension = false) -> std::optional<size_t> {
    auto Alternatives = baseAlternatives(Bases, Size);
    if (!Alternatives)
      return std::nullopt;
    return pushQuery(Queries, Candidate, Use, *Alternatives, AllowZeroExtension,
                     AllowSignExtension);
  };
  auto pushSingleBaseQuery = [&](std::vector<JumpTableValueQuery> &Queries,
                                 const NdVar &Candidate, const LowOp &Use,
                                 va_t Base, uint16_t Size) {
    const std::array<JumpTableValueOccurrence, 2> Alternatives = {
        JumpTableValueOccurrence{NdVar::address(Base, Size), InvalidVA, -1,
                                 /*DefinedAtPoint=*/false},
        JumpTableValueOccurrence{NdVar::scalar(Base, Size), InvalidVA, -1,
                                 /*DefinedAtPoint=*/false}};
    return pushQuery(Queries, Candidate, Use,
                     llvm::ArrayRef<JumpTableValueOccurrence>(
                         Alternatives.data(), LinkedI386GOT == Base ? 2 : 1));
  };
  auto pushIndex = [&](std::vector<size_t> &Indices, size_t Index) {
    if (!ensureAppendCapacity(Indices) || !consumeWork())
      return false;
    Indices.push_back(Index);
    return true;
  };

  // Phase 1: authenticate every scaled-index occurrence once.  The previous
  // implementation paired every ADD with every scale op separately for every
  // LOAD site, which both multiplied graph queries and rejected ordinary
  // shared computed-goto dispatches by exhausting the pair budget.  Here a
  // scale definition is proved independently, then reused as an allowed value
  // occurrence by all address expressions for that role.
  struct ScaleProof {
    size_t RoleIndex = 0;
    const LowOp *Scale = nullptr;
    size_t QueryIndex = 0;
  };
  auto scaleIndexSide = [](const LowOp &Scale, uint64_t AddressScale) -> int {
    if ((!Scale.Output.isReg() && !Scale.Output.isTemp()) ||
        Scale.NumInputs < 2 ||
        (Scale.Opcode != NdOp::INT_MULT && Scale.Opcode != NdOp::INT_LEFT))
      return -1;
    if (Scale.Opcode == NdOp::INT_MULT) {
      if (Scale.Inputs[0].isConst() && Scale.Inputs[0].Offset == AddressScale)
        return 1;
      if (Scale.Inputs[1].isConst() && Scale.Inputs[1].Offset == AddressScale)
        return 0;
      return -1;
    }
    if (Scale.Inputs[1].isConst() && Scale.Inputs[1].Offset < 64 &&
        (uint64_t{1} << Scale.Inputs[1].Offset) == AddressScale)
      return 0;
    return -1;
  };
  std::vector<JumpTableValueQuery> ScaleQueries;
  std::vector<ScaleProof> ScaleProofs;
  auto proveScaleQueries = [&](const std::vector<JumpTableValueQuery> &Queries)
      -> std::optional<std::vector<bool>> {
    if (Queries.empty())
      return std::vector<bool>{};
    bool QueriesComplete = true;
    std::vector<bool> Results = tableValuesMatchAtUses(
        Queries, &QueriesComplete, nullptr, InvalidVA, nullptr,
        AggregateEvidenceBudget, limits::kMaxJumpTableRoleMatchEvidenceWork,
        nullptr, nullptr, limits::kMaxJumpTableLargeExpressionRoleResolverDepth,
        CertifiedEdgeOverrides, UseGroupContext, &QueryScope);
    if (!QueriesComplete || Results.size() != Queries.size()) {
      Complete = false;
      return std::nullopt;
    }
    return Results;
  };
  if (!consumeWork(4))
    return false;
  for (size_t RoleIndex = 0; RoleIndex < Roles.size(); ++RoleIndex) {
    if (!consumeWork())
      return false;
    RoleState &State = Roles[RoleIndex];
    const JumpTableLoadRole &Role = *State.Role;
    if (State.OriginalCheckedAddress)
      continue;
    if (Role.AddressScale == 1) {
      if (!consumeProduct(Role.Indices.size(), 3))
        return false;
      State.DynamicAlternatives.reserve(Role.Indices.size());
      State.DynamicAlternatives.insert(State.DynamicAlternatives.end(),
                                       Role.Indices.begin(),
                                       Role.Indices.end());
      continue;
    }

    // What the first shifts of `(X << 32) >> (32 - K)` leave, for an index
    // recorded as such a shift's operand.
    std::vector<JumpTableValueOccurrence> RaisedIndices;
    std::vector<JumpTableValueOccurrence> ExtendedIndices;

    // Prefer the role's own exact index-use occurrences.  They identify the
    // scale feeding this LOAD without asking whether unrelated scale
    // instructions elsewhere in the function happen to carry the same
    // loop-carried value.  Only roles lacking a direct occurrence need the
    // broader point-sensitive discovery batch below.
    for (const JumpTableValueOccurrence &Index : Role.Indices) {
      if (!consumeWork())
        return false;
      if (Index.DefinedAtPoint || Index.Addr == InvalidVA || Index.Seq < 0)
        continue;
      if (!consumeWork(orderedSetLookupWork(Insns.size())))
        return false;
      const bool SignedWord = hasMIPS32BitAddressIn64BitGPR(CurrentImg->Arch);
      const bool N64 = isMIPSN64(CurrentImg->Arch);
      auto InsnIt = Insns.lower_bound(Index.Addr);
      if (InsnIt == Insns.end() || InsnIt->first != Index.Addr) {
        if ((!SignedWord && !N64) || InsnIt == Insns.begin())
          continue;
        --InsnIt;
        const auto &Slot = InsnIt->second.DelaySlot;
        if (!Slot || Index.Addr - InsnIt->first != Slot->Offset)
          continue;
      }
      if (InsnIt->second.IsInstructionGuard)
        continue;
      if (!consumeProduct(InsnIt->second.Ops.size(), 3))
        return false;
      const LowOp *ExactScale = nullptr;
      for (const LowOp &Op : InsnIt->second.Ops) {
        if (Op.Addr != Index.Addr || Op.Seq != Index.Seq)
          continue;
        if (ExactScale) {
          ExactScale = nullptr;
          break;
        }
        ExactScale = &Op;
      }
      if (!ExactScale)
        continue;
      if (!consumeWork(9))
        return false;
      const LowOp *Mask = N64 && ExactScale != &InsnIt->second.Ops.back()
                              ? std::next(ExactScale)
                              : nullptr;
      if (Mask && extractsLowWord(*ExactScale, *Mask) &&
          ExactScale->Inputs[0] == Index.Value) {
        if (!ensureAppendCapacity(ExtendedIndices) || !consumeWork())
          return false;
        ExtendedIndices.push_back(occurrenceFor(*Mask));
        continue;
      }
      if (raisesLowHalf(*ExactScale) &&
          sameVar(guestAddressView(ExactScale->Inputs[0]),
                  guestAddressView(Index.Value))) {
        if (!ensureAppendCapacity(RaisedIndices) || !consumeWork())
          return false;
        RaisedIndices.push_back(occurrenceFor(*ExactScale));
        continue;
      }
      // An extended-register operand (AArch64 `[xN, wM, uxtw #s]`) widens the
      // recorded index before scaling it. Follow that one extension, when the
      // role allows it, to the scale in the same instruction that consumes
      // its result.
      NdVar ScaledIndex = Index.Value;
      const LowOp &IndexUse = *ExactScale;
      const bool LowWord = SignedWord && isMIPSLowWord(IndexUse) &&
                           IndexUse.Inputs[0] == Index.Value;
      if (IndexUse.Output.isTemp() &&
          (LowWord ||
           (IndexUse.NumInputs == 1 &&
            ((IndexUse.Opcode == NdOp::INT_ZEXT && Role.AllowZeroExtension) ||
             (IndexUse.Opcode == NdOp::INT_SEXT &&
              Role.AllowSignExtension))))) {
        if (!sameVar(guestAddressView(IndexUse.Inputs[0]),
                     guestAddressView(Index.Value)) ||
            !consumeProduct(InsnIt->second.Ops.size(), 3))
          continue;
        ExactScale = nullptr;
        bool Ambiguous = false;
        for (const LowOp &Op : InsnIt->second.Ops) {
          if (Op.Addr != IndexUse.Addr || Op.Seq <= IndexUse.Seq)
            continue;
          const int Side = scaleIndexSide(Op, Role.AddressScale);
          if (Side >= 0 && sameVar(Op.Inputs[Side], IndexUse.Output)) {
            Ambiguous |= ExactScale != nullptr;
            ExactScale = &Op;
          }
          if (sameVar(Op.Output, IndexUse.Output))
            break;
        }
        if (!ExactScale || Ambiguous)
          continue;
        ScaledIndex = IndexUse.Output;
      } else if (IndexUse.NumInputs == 1 && IndexUse.Output.isReg() &&
                 IndexUse.Output.Size > IndexUse.Inputs[0].Size &&
                 ((IndexUse.Opcode == NdOp::INT_ZEXT &&
                   Role.AllowZeroExtension) ||
                  (IndexUse.Opcode == NdOp::INT_SEXT &&
                   Role.AllowSignExtension)) &&
                 Role.Load.Addr != InvalidVA &&
                 Role.Load.Addr >= IndexUse.Addr) {
        // x86 writes a 32-bit register through an implicit zero-extend of the
        // whole register (`mov 0x6ea4(%rdi), %ecx` lifts as COPY ECX and
        // INT_ZEXT RCX), and the LOAD's own instruction scales that register
        // (`movslq (%r9,%rcx,4)`).  Follow the extended register forward
        // through the rest of its block, up to the role's LOAD, while nothing
        // writes any byte of it, calls, or runs predicated: straight-line code
        // carries it unchanged to the one scale that reads it.
        if (!sameVar(guestAddressView(IndexUse.Inputs[0]),
                     guestAddressView(Index.Value)))
          continue;
        const NdVar &Extended = IndexUse.Output;
        auto writesExtended = [&](const LowOp &Op) {
          return Op.Output.Space == Extended.Space && Op.Output.Size != 0 &&
                 Op.Output.Offset < Extended.Offset + Extended.Size &&
                 Extended.Offset < Op.Output.Offset + Op.Output.Size;
        };
        ExactScale = nullptr;
        bool Ambiguous = false;
        bool Stopped = false;
        for (auto It = InsnIt;
             It != Insns.end() && !Stopped && It->first <= Role.Load.Addr;
             ++It) {
          if (!consumeWork(orderedSetLookupWork(BlockStarts.size())))
            return false;
          if (It != InsnIt &&
              (BlockStarts.count(It->first) || It->second.IsInstructionGuard))
            break;
          if (!consumeProduct(It->second.Ops.size(), 2))
            return false;
          for (const LowOp &Op : It->second.Ops) {
            if (It == InsnIt && Op.Seq <= IndexUse.Seq)
              continue;
            if ((It->first == Role.Load.Addr && Op.Seq >= Role.Load.Seq) ||
                Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
              Stopped = true;
              break;
            }
            const int Side = scaleIndexSide(Op, Role.AddressScale);
            if (Side >= 0 && sameVar(Op.Inputs[Side], Extended)) {
              Ambiguous |= ExactScale != nullptr;
              ExactScale = &Op;
            }
            if (writesExtended(Op)) {
              Stopped = true;
              break;
            }
          }
        }
        if (!ExactScale || Ambiguous)
          continue;
        ScaledIndex = Extended;
      }
      const int IndexSide = scaleIndexSide(*ExactScale, Role.AddressScale);
      if (IndexSide < 0 ||
          !sameVar(guestAddressView(ExactScale->Inputs[IndexSide]),
                   guestAddressView(ScaledIndex)))
        continue;
      if (!ensureAppendCapacity(State.DynamicAlternatives) || !consumeWork())
        return false;
      State.DynamicAlternatives.push_back({guestAddressView(ExactScale->Output),
                                           ExactScale->Addr, ExactScale->Seq,
                                           /*DefinedAtPoint=*/true});
    }
    if (!State.DynamicAlternatives.empty())
      continue;

    // A second shift that reads one of those on every path extends the index
    // and scales it by 2^K, or only extends it for a scale of its own.
    if (!RaisedIndices.empty()) {
      if (!chargeInsnInventoryScan(/*OperationWork=*/9))
        return false;
      std::vector<JumpTableValueQuery> RaisedQueries;
      std::vector<const LowOp *> SecondShifts;
      for (const auto &[Addr, Insn] : Insns) {
        (void)Addr;
        if (Insn.IsInstructionGuard)
          continue;
        for (const LowOp &Op : Insn.Ops) {
          const std::optional<uint32_t> Scale = raisedHalfScale(Op);
          if (!Scale ||
              (*Scale != 0 && (uint64_t{1} << *Scale) != Role.AddressScale))
            continue;
          if (!pushQuery(RaisedQueries, Op.Inputs[0], Op, RaisedIndices) ||
              !ensureAppendCapacity(SecondShifts) || !consumeWork())
            return false;
          SecondShifts.push_back(&Op);
        }
      }
      const std::optional<std::vector<bool>> ReadsRaised =
          proveScaleQueries(RaisedQueries);
      if (!ReadsRaised)
        return false;
      for (size_t I = 0; I < SecondShifts.size(); ++I) {
        if (!(*ReadsRaised)[I])
          continue;
        auto &Found = raisedHalfScale(*SecondShifts[I]) == 0
                          ? ExtendedIndices
                          : State.DynamicAlternatives;
        if (!ensureAppendCapacity(Found) || !consumeWork())
          return false;
        JumpTableValueOccurrence Extended = occurrenceFor(*SecondShifts[I]);
        Extended.Value = guestAddressView(Extended.Value);
        Found.push_back(Extended);
      }
      if (!State.DynamicAlternatives.empty())
        continue;
    }
    if (!consumeWork(Role.Indices.size()))
      return false;
    std::vector<JumpTableValueOccurrence> ScaledValues = Role.Indices;
    ScaledValues.insert(ScaledValues.end(), ExtendedIndices.begin(),
                        ExtendedIndices.end());

    if (!chargeInsnInventoryScan(/*OperationWork=*/9))
      return false;
    for (const auto &[Addr, Insn] : Insns) {
      (void)Addr;
      if (Insn.IsInstructionGuard)
        continue;
      for (const LowOp &Scale : Insn.Ops) {
        const int IndexSide = scaleIndexSide(Scale, Role.AddressScale);
        if (IndexSide < 0)
          continue;
        const NdVar IndexValue = guestAddressView(Scale.Inputs[IndexSide]);
        if (!consumeProduct(Role.Indices.size(), 6))
          return false;
        const bool IsExactRecordedUse = std::any_of(
            Role.Indices.begin(), Role.Indices.end(),
            [&](const JumpTableValueOccurrence &Index) {
              return !Index.DefinedAtPoint && Index.Addr == Scale.Addr &&
                     Index.Seq == Scale.Seq &&
                     sameVar(guestAddressView(Index.Value), IndexValue);
            });
        if (IsExactRecordedUse) {
          if (!ensureAppendCapacity(State.DynamicAlternatives) ||
              !consumeWork())
            return false;
          State.DynamicAlternatives.push_back({guestAddressView(Scale.Output),
                                               Scale.Addr, Scale.Seq,
                                               /*DefinedAtPoint=*/true});
          continue;
        }
        auto Query =
            pushQuery(ScaleQueries, IndexValue, Scale, ScaledValues,
                      Role.AllowZeroExtension, Role.AllowSignExtension);
        if (!Query)
          return false;
        if (!ensureAppendCapacity(ScaleProofs) || !consumeWork())
          return false;
        ScaleProofs.push_back({RoleIndex, &Scale, *Query});
      }
    }
  }
  const std::optional<std::vector<bool>> ScalesIndex =
      proveScaleQueries(ScaleQueries);
  if (!ScalesIndex)
    return false;
  if (!ScaleQueries.empty()) {
    for (const ScaleProof &Proof : ScaleProofs) {
      if (!consumeWork())
        return false;
      if (Proof.QueryIndex < ScalesIndex->size() &&
          (*ScalesIndex)[Proof.QueryIndex]) {
        if (!ensureAppendCapacity(Roles[Proof.RoleIndex].DynamicAlternatives) ||
            !consumeWork())
          return false;
        Roles[Proof.RoleIndex].DynamicAlternatives.push_back(
            {guestAddressView(Proof.Scale->Output), Proof.Scale->Addr,
             Proof.Scale->Seq, /*DefinedAtPoint=*/true});
      }
    }
  }
  for (size_t RoleIndex = 0; RoleIndex < Roles.size(); ++RoleIndex) {
    if (!consumeWork())
      return false;
    const RoleState &State = Roles[RoleIndex];
    if (!State.OriginalCheckedAddress && State.DynamicAlternatives.empty()) {
      return false;
    }
  }

  // Phase 2: authenticate complete base-plus-index address definitions.  Each
  // candidate ADD carries two exact value proofs; no physical-register or
  // lexical-nearest definition is trusted.
  struct AddressProof {
    size_t RoleIndex = 0;
    const LowOp *Add = nullptr;
    JumpTableValueOccurrence Address;
    JumpTableValueOccurrence DynamicIndex;
    std::vector<size_t> QueryIndices;
  };
  auto overlaps = [](const NdVar &A, const NdVar &B) {
    if (A.Space != B.Space || A.Size == 0 || B.Size == 0)
      return false;
    const uint64_t AEnd = A.Offset + A.Size;
    const uint64_t BEnd = B.Offset + B.Size;
    if (AEnd < A.Offset || BEnd < B.Offset)
      return true;
    return A.Offset < BEnd && B.Offset < AEnd;
  };
  auto localCopyChainMatchesUse = [&](const JumpTableValueOccurrence &Source,
                                      const NdVar &UseValue, const LowOp &Use) {
    if (!Source.DefinedAtPoint || Source.Addr != Use.Addr || Source.Seq < 0 ||
        Source.Seq >= Use.Seq)
      return false;
    if (!consumeWork(orderedSetLookupWork(Insns.size())))
      return false;
    auto InsnIt = Insns.find(Use.Addr);
    if (InsnIt == Insns.end() || InsnIt->second.IsInstructionGuard)
      return false;
    if (!consumeWork() || !consumeWork(InsnIt->second.Ops.size()))
      return false;
    std::vector<NdVar> Equivalent;
    if (!consumeWork(2))
      return false;
    if (!ensureAppendCapacity(Equivalent) || !consumeWork())
      return false;
    Equivalent.push_back(guestAddressView(Source.Value));
    for (const LowOp &Op : InsnIt->second.Ops) {
      if (Op.Seq <= Source.Seq)
        continue;
      if (Op.Seq >= Use.Seq)
        break;
      const NdVar Output = guestAddressView(Op.Output);
      if (!consumeProduct(Equivalent.size(), 3))
        return false;
      const bool CopiesEquivalent =
          Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
          Output.Size == guestAddressView(Op.Inputs[0]).Size &&
          std::any_of(Equivalent.begin(), Equivalent.end(),
                      [&](const NdVar &Value) {
                        return sameVar(Value, guestAddressView(Op.Inputs[0]));
                      });
      if (!consumeProduct(Equivalent.size(), 7))
        return false;
      Equivalent.erase(std::remove_if(Equivalent.begin(), Equivalent.end(),
                                      [&](const NdVar &Value) {
                                        return overlaps(Value, Output);
                                      }),
                       Equivalent.end());
      if (!consumeProduct(Equivalent.size(), 3))
        return false;
      if (CopiesEquivalent && std::none_of(Equivalent.begin(), Equivalent.end(),
                                           [&](const NdVar &Value) {
                                             return sameVar(Value, Output);
                                           })) {
        if (!ensureAppendCapacity(Equivalent) || !consumeWork())
          return false;
        Equivalent.push_back(Output);
      }
    }
    const NdVar GuestUse = guestAddressView(UseValue);
    if (!consumeProduct(Equivalent.size(), 3))
      return false;
    return std::any_of(
        Equivalent.begin(), Equivalent.end(),
        [&](const NdVar &Value) { return sameVar(Value, GuestUse); });
  };
  std::vector<JumpTableValueQuery> AddressQueries;
  std::vector<AddressProof> AddressProofs;
  if (!consumeWork(4))
    return false;
  auto exactOpAt = [&](va_t Addr, int Seq) -> const LowOp * {
    if (!consumeWork(orderedSetLookupWork(Insns.size())))
      return nullptr;
    auto InsnIt = Insns.find(Addr);
    if (InsnIt == Insns.end() || InsnIt->second.IsInstructionGuard)
      return nullptr;
    const LowOp *Found = nullptr;
    if (!consumeProduct(InsnIt->second.Ops.size(), 3))
      return nullptr;
    for (const LowOp &Op : InsnIt->second.Ops) {
      if (Op.Addr != Addr || Op.Seq != Seq)
        continue;
      if (Found)
        return nullptr;
      Found = &Op;
    }
    return Found;
  };
  auto proofRegistersOverlap = [](const NdVar &Left, const NdVar &Right) {
    if (!Left.isReg() || !Right.isReg() || Left.Size == 0 || Right.Size == 0)
      return false;
    const uint64_t LeftEnd = Left.Offset + Left.Size;
    const uint64_t RightEnd = Right.Offset + Right.Size;
    return Left.Offset < RightEnd && Right.Offset < LeftEnd;
  };
  auto proofValueClobbers = [&](const NdVar &Output, const NdVar &Value) {
    return Output.Size != 0 &&
           (Output == Value || proofRegistersOverlap(Output, Value));
  };
  auto exactRelocationFreeAddressProof = [&](const RelocatedInstructionAddressOccurrence
                                                 &Occurrence) {
    if (!consumeWork(15))
      return false;
    if (!CurrentImg || Occurrence.Authority !=
                           RelocatedInstructionAddressProofKind::
                               AArch64RelocationFreeDataDereference)
      return false;
    const uint16_t PointerSize = CurrentImg->getPointerSize();
    if (CurrentImg->Arch != Arch::AArch64 || CurrentImg->IsRelocatable ||
        PointerSize == 0 || PointerSize > sizeof(va_t) ||
        Occurrence.FieldVA != InvalidVA || Occurrence.Width != PointerSize ||
        !Occurrence.DefinesOutput || Occurrence.OutputMayDepend ||
        Occurrence.Provenance != ConstantAddressProvenance::DataAddress ||
        Occurrence.TargetVA == InvalidVA ||
        Occurrence.TargetOwnerVA == InvalidVA ||
        Occurrence.ArithmeticProof.empty() ||
        Occurrence.ArithmeticProof.size() >
            ::neverd::limits::ir::
                kJumpTableResolverSliceCFGBuilderTableLoadAddressesMatchRoleExactRelocationFreeAddressProofOccurrenceArithmeticProofSizeLimit)
      return false;
    if (!consumeWork(orderedSetLookupWork(Insns.size())))
      return false;
    const auto RootRec = Insns.find(Occurrence.SeedInstructionAddr);
    const LowOp *Root =
        exactOpAt(Occurrence.SeedInstructionAddr, Occurrence.SeedOpSeq);
    if (!consumeWork(28))
      return false;
    if (RootRec == Insns.end() || !Root || RootRec->second.Ops.size() != 1 ||
        RootRec->second.Size == 0 ||
        RootRec->second.Size > InvalidVA - RootRec->second.Addr ||
        RootRec->second.IsBranch || RootRec->second.IsCall ||
        RootRec->second.IsRet || RootRec->second.IsOpaqueTerminator ||
        RootRec->second.IsResumableTerminator ||
        Root->Opcode != Occurrence.SeedOpcode || Root->Opcode != NdOp::COPY ||
        Root->NumInputs != 1 ||
        Root->Inputs[0] != Occurrence.SeedInputWitness ||
        Root->Output != Occurrence.SeedOutputWitness || !Root->Output.isReg() ||
        Root->Output.Size != PointerSize || !Root->Inputs[0].isConst() ||
        Root->Inputs[0].Size != PointerSize ||
        Root->Inputs[0].Provenance !=
            ConstantAddressProvenance::AddressFragment)
      return false;

    const unsigned PointerBits = static_cast<unsigned>(PointerSize) * 8;
    const uint64_t PointerMask = PointerBits == 64
                                     ? std::numeric_limits<uint64_t>::max()
                                     : (uint64_t{1} << PointerBits) - 1;
    auto canonicalScalar =
        [&](const LowOp &Op,
            const RelocatedInstructionAddressArithmeticStep &Step)
        -> std::optional<uint64_t> {
      if (!Step.ScalarInputWitness.isConst() ||
          Step.ScalarInputWitness.Provenance !=
              ConstantAddressProvenance::Scalar)
        return std::nullopt;
      if (Step.ScalarInputWitness.Size == PointerSize)
        return Step.ScalarInputWitness.Offset & PointerMask;
      if (PointerSize != 8 || Step.ScalarInputWitness.Size != 4 ||
          Step.BaseInputIndex != 0)
        return std::nullopt;
      if (!consumeProduct(CurrentImg->Segments.size(), 2) || !consumeWork(15))
        return std::nullopt;
      const uint8_t *Bytes = CurrentImg->readVA(Op.Addr, sizeof(uint32_t));
      if (!Bytes)
        return std::nullopt;
      const uint32_t Word = readLE<uint32_t>(Bytes);
      if ((Word & 0x1f000000u) != 0x11000000u || (Word & 0x80000000u) == 0 ||
          (Word & 0x20000000u) != 0 ||
          (((Word & 0x40000000u) != 0) != (Op.Opcode == NdOp::INT_SUB)))
        return std::nullopt;
      const uint64_t Encoded = uint64_t((Word >> 10) & 0xfffu)
                               << (((Word >> 22) & 1u) ? 12 : 0);
      return Encoded == Step.ScalarInputWitness.Offset
                 ? std::optional<uint64_t>(Encoded)
                 : std::nullopt;
    };
    NdVar Current = Root->Output;
    va_t Address = Root->Inputs[0].Offset;
    va_t ExpectedAddress = RootRec->second.Addr + RootRec->second.Size;
    for (const RelocatedInstructionAddressArithmeticStep &Step :
         Occurrence.ArithmeticProof) {
      if (!consumeWork(45))
        return false;
      if (!consumeWork(orderedSetLookupWork(Insns.size())))
        return false;
      const auto Rec = Insns.find(Step.InstructionAddr);
      const LowOp *Op = exactOpAt(Step.InstructionAddr, Step.OpSeq);
      if (Rec == Insns.end() || !Op || Rec->second.Addr != ExpectedAddress ||
          Rec->second.Size == 0 ||
          Rec->second.Size > InvalidVA - Rec->second.Addr ||
          Rec->second.IsBranch || Rec->second.IsCall || Rec->second.IsRet ||
          Rec->second.IsOpaqueTerminator || Rec->second.IsResumableTerminator ||
          (Step.Opcode != NdOp::INT_ADD && Step.Opcode != NdOp::INT_SUB) ||
          Op->Opcode != Step.Opcode || Op->NumInputs != 2 ||
          Step.BaseInputIndex > 1 ||
          (Op->Opcode == NdOp::INT_SUB && Step.BaseInputIndex != 0) ||
          Op->Inputs[Step.BaseInputIndex] != Step.BaseInputWitness ||
          Op->Inputs[1 - Step.BaseInputIndex] != Step.ScalarInputWitness ||
          Op->Output != Step.OutputWitness ||
          (!Op->Output.isReg() && !Op->Output.isTemp()) ||
          Op->Output.Size != PointerSize ||
          Step.BaseInputWitness.Size != PointerSize)
        return false;
      if (!consumeWork(orderedSetLookupWork(
              CurrentImg->InstructionAddressMaterializations.size())))
        return false;
      if (CurrentImg->InstructionAddressMaterializations.count(Op->Addr))
        return false;
      if (!consumeProduct(Rec->second.Ops.size(), 35))
        return false;

      // AArch64 unsigned-offset memory operations lower as an
      // instruction-local COPY/ADD/LOAD chain. Reconstruct only full-width
      // COPY aliases into the authenticated arithmetic input. P-code may
      // preserve the architectural register while also materializing a
      // bookkeeping temporary, so a COPY does not consume its source. Any
      // unrelated memory effect or alias clobber fails closed.
      std::vector<NdVar> BaseAliases;
      if (!consumeWork(2))
        return false;
      if (!ensureAppendCapacity(BaseAliases) || !consumeWork())
        return false;
      BaseAliases.push_back(Current);
      bool SawArithmetic = false;
      for (const LowOp &Other : Rec->second.Ops) {
        if (&Other == Op) {
          if (!consumeProduct(BaseAliases.size(), 5) ||
              std::find(BaseAliases.begin(), BaseAliases.end(),
                        Step.BaseInputWitness) == BaseAliases.end())
            return false;
          SawArithmetic = true;
          continue;
        }
        const LowMemoryOperandView Memory = lowMemoryOperands(Other);
        if (!SawArithmetic) {
          if (Memory.Complete)
            return false;
          if (!consumeProduct(BaseAliases.size(), 5))
            return false;
          const bool CopiesAlias =
              Other.Opcode == NdOp::COPY && Other.NumInputs == 1 &&
              (Other.Output.isReg() || Other.Output.isTemp()) &&
              Other.Output.Size == PointerSize &&
              std::find(BaseAliases.begin(), BaseAliases.end(),
                        Other.Inputs[0]) != BaseAliases.end();
          if (CopiesAlias) {
            if (!consumeProduct(BaseAliases.size(), 5))
              return false;
            if (std::find(BaseAliases.begin(), BaseAliases.end(),
                          Other.Output) == BaseAliases.end()) {
              if (!ensureAppendCapacity(BaseAliases) || !consumeWork())
                return false;
              BaseAliases.push_back(Other.Output);
            }
            continue;
          }
          if (!consumeProduct(BaseAliases.size(), 12) ||
              std::any_of(BaseAliases.begin(), BaseAliases.end(),
                          [&](const NdVar &Alias) {
                            return proofValueClobbers(Other.Output, Alias);
                          }) ||
              proofValueClobbers(Other.Output, Op->Output))
            return false;
          continue;
        }

        const bool SameRecordFinalDereference =
            &Step == &Occurrence.ArithmeticProof.back() &&
            Occurrence.DereferenceInstructionAddr == Step.InstructionAddr;
        if (!SameRecordFinalDereference &&
            (Memory.Complete || proofValueClobbers(Other.Output, Current) ||
             proofValueClobbers(Other.Output, Op->Output)))
          return false;
      }
      if (!SawArithmetic)
        return false;
      const std::optional<uint64_t> Delta = canonicalScalar(*Op, Step);
      if (!Delta || Address > PointerMask ||
          (Op->Opcode == NdOp::INT_ADD && *Delta > PointerMask - Address) ||
          (Op->Opcode == NdOp::INT_SUB && *Delta > Address))
        return false;
      Address =
          Op->Opcode == NdOp::INT_ADD ? Address + *Delta : Address - *Delta;
      Current = Op->Output;
      ExpectedAddress =
          (&Step == &Occurrence.ArithmeticProof.back() &&
           Occurrence.DereferenceInstructionAddr == Step.InstructionAddr)
              ? Rec->second.Addr
              : Rec->second.Addr + Rec->second.Size;
    }
    const RelocatedInstructionAddressArithmeticStep &Final =
        Occurrence.ArithmeticProof.back();
    if (!consumeWork(9))
      return false;
    if (Occurrence.InstructionAddr != Final.InstructionAddr ||
        Occurrence.OpSeq != Final.OpSeq ||
        Occurrence.OutputOpcode != Final.Opcode ||
        Occurrence.OutputWitness != Final.OutputWitness ||
        Occurrence.TargetVA != Address)
      return false;

    if (!consumeWork(11) || !consumeWork(orderedSetLookupWork(Insns.size())))
      return false;
    const auto DereferenceRec =
        Insns.find(Occurrence.DereferenceInstructionAddr);
    const LowOp *Dereference = exactOpAt(Occurrence.DereferenceInstructionAddr,
                                         Occurrence.DereferenceOpSeq);
    if (Dereference && Dereference->Opcode == NdOp::CALL) {
      if (!consumeProduct(32, 32) ||
          !consumeProduct(CurrentImg->Imports.size(), 4) ||
          !consumeProduct(CurrentImg->Relocations.size(), 4) ||
          !consumeProduct(CurrentImg->Sections.size(), 8) ||
          !consumeProduct(CurrentImg->Segments.size(), 8))
        return false;
      return importedMemoryCopyDereferenceMatches(
          *CurrentImg, Insns, *Dereference, Occurrence, Current, Address,
          ExpectedAddress);
    }
    if (DereferenceRec == Insns.end() || !Dereference ||
        DereferenceRec->second.Addr != ExpectedAddress ||
        DereferenceRec->second.IsBranch || DereferenceRec->second.IsCall ||
        DereferenceRec->second.IsRet ||
        DereferenceRec->second.IsOpaqueTerminator ||
        DereferenceRec->second.IsResumableTerminator ||
        Dereference->Opcode != Occurrence.DereferenceOpcode ||
        (Dereference->Opcode != NdOp::LOAD &&
         Dereference->Opcode != NdOp::STORE &&
         !lowAArch64AddressMemoryShapeIsValid(*Dereference)))
      return false;
    NdVar DereferenceAddress = Current;
    bool SawDereference = false;
    LowImageBaseMemoryWitness Memory;
    bool SawFinalArithmetic =
        DereferenceRec->second.Addr != Final.InstructionAddr;
    if (!consumeProduct(DereferenceRec->second.Ops.size(), 37))
      return false;
    for (const LowOp &Op : DereferenceRec->second.Ops) {
      if (!SawFinalArithmetic) {
        if (Op.Addr == Final.InstructionAddr && Op.Seq == Final.OpSeq) {
          SawFinalArithmetic = true;
          continue;
        }
        continue;
      }
      if (&Op == Dereference) {
        if (lowAArch64AddressMemoryShapeIsValid(Op) &&
            !consumeImmutableDataSpanQuery())
          return false;
        Memory = lowImageBaseMemoryWitness(*CurrentImg, Op, Address,
                                           Occurrence.TargetOwnerVA);
        if (!Memory.Complete || !Memory.Base ||
            *Memory.Base != DereferenceAddress || SawDereference ||
            proofValueClobbers(Op.Output, Current))
          return false;
        SawDereference = true;
        continue;
      }
      if (lowMemoryOperands(Op).Complete ||
          lowAArch64AddressMemoryShapeIsValid(Op) ||
          proofValueClobbers(Op.Output, Current))
        return false;
      if (!SawDereference) {
        if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
            Op.Inputs[0] != DereferenceAddress ||
            (!Op.Output.isReg() && !Op.Output.isTemp()) ||
            Op.Output.Size != PointerSize ||
            (Op.Output.isReg() && proofRegistersOverlap(Op.Output, Current)))
          return false;
        DereferenceAddress = Op.Output;
      }
    }
    if (!consumeWork(22))
      return false;
    if (!SawFinalArithmetic || !SawDereference || !Memory.Complete ||
        !Memory.Base ||
        DereferenceAddress != Occurrence.DereferenceAddressWitness ||
        *Memory.Base != DereferenceAddress ||
        Memory.AccessSize != Occurrence.DereferenceAccessSize ||
        Memory.AccessSize == 0 || Memory.AccessSize - 1 > InvalidVA - Address)
      return false;
    const va_t Last = Address + Memory.AccessSize - 1;
    if (!consumeProduct(CurrentImg->Segments.size(), 8) ||
        !consumeProduct(CurrentImg->Sections.size(), 6) || !consumeWork(110))
      return false;
    if (!consumeObjectDataQuery() ||
        !CurrentImg->hasObjectDataProvenance(Address) ||
        !consumeObjectDataQuery() ||
        !CurrentImg->hasObjectDataProvenance(Last) ||
        !consumeExecutableOwnerQuery() ||
        CurrentImg->hasExecutableCodeOwnerAt(Address, ExecutableCodeOwners) ||
        !consumeExecutableOwnerQuery() ||
        CurrentImg->hasExecutableCodeOwnerAt(Last, ExecutableCodeOwners) ||
        isRuntimeWritableAddress(*CurrentImg, Address) ||
        isRuntimeWritableAddress(*CurrentImg, Last) ||
        !consumeRelocatedOwnerQuery() ||
        !CurrentImg->relocatedTargetBelongsToOwner(
            Address, Occurrence.TargetOwnerVA, ExecutableCodeOwners))
      return false;
    if (!consumeProduct(CurrentImg->Segments.size(), 4) ||
        !consumeProduct(CurrentImg->Sections.size(), 6))
      return false;
    const Section *StartSection = CurrentImg->getSectionFor(Address);
    const Section *LastSection = CurrentImg->getSectionFor(Last);
    if (StartSection || LastSection)
      return StartSection && StartSection == LastSection &&
             StartSection->VA == Occurrence.TargetOwnerVA;
    if (!consumeProduct(CurrentImg->Segments.size(), 4))
      return false;
    const Segment *StartSegment = CurrentImg->getSegmentFor(Address);
    const Segment *LastSegment = CurrentImg->getSegmentFor(Last);
    return StartSegment && StartSegment == LastSegment &&
           StartSegment->VA == Occurrence.TargetOwnerVA;
  };
  auto exactAddressProducer = [&](const JumpTableValueOccurrence &Producer,
                                  va_t FieldVA, va_t ProducerTargetVA,
                                  va_t StaticAddress,
                                  ConstantAddressProvenance Provenance,
                                  va_t OwnerVA) {
    if (Provenance != ConstantAddressProvenance::DataAddress ||
        OwnerVA == InvalidVA || ProducerTargetVA == InvalidVA ||
        StaticAddress == InvalidVA || Producer.Addr == InvalidVA ||
        Producer.Seq < 0)
      return false;
    if (!consumeRelocatedOwnerQuery() || !consumeRelocatedOwnerQuery())
      return false;
    if (!CurrentImg->relocatedTargetBelongsToOwner(ProducerTargetVA, OwnerVA,
                                                   ExecutableCodeOwners) ||
        !CurrentImg->relocatedTargetBelongsToOwner(StaticAddress, OwnerVA,
                                                   ExecutableCodeOwners))
      return false;
    const LowOp *Op = exactOpAt(Producer.Addr, Producer.Seq);
    if (!Op)
      return false;
    const RelocatedInstructionAddressOccurrence *Exact = nullptr;
    if (!consumeProduct(RelocatedInstructionAddressOccurrences.size(), 27))
      return false;
    for (const RelocatedInstructionAddressOccurrence &Occurrence :
         RelocatedInstructionAddressOccurrences) {
      if (Occurrence.InstructionAddr != Producer.Addr ||
          Occurrence.OpSeq != Producer.Seq || Occurrence.FieldVA != FieldVA ||
          Occurrence.TargetVA != ProducerTargetVA ||
          Occurrence.TargetOwnerVA != OwnerVA ||
          Occurrence.Provenance != Provenance || Occurrence.OutputMayDepend)
        continue;
      const bool LoaderAuthority =
          Occurrence.Authority ==
              RelocatedInstructionAddressProofKind::LoaderField &&
          FieldVA != InvalidVA;
      const bool RelocationFreeAuthority =
          FieldVA == InvalidVA && exactRelocationFreeAddressProof(Occurrence);
      if (!LoaderAuthority && !RelocationFreeAuthority)
        continue;
      bool Matches = false;
      if (Occurrence.DefinesOutput) {
        Matches = Producer.DefinedAtPoint &&
                  Op->Opcode == Occurrence.OutputOpcode &&
                  Op->Output == Occurrence.OutputWitness &&
                  Producer.Value == Op->Output;
      } else if (!Producer.DefinedAtPoint && Occurrence.InputIndex >= 0 &&
                 Occurrence.InputIndex < Op->NumInputs) {
        Matches = Op->Inputs[Occurrence.InputIndex] == Producer.Value &&
                  Producer.Value.isConst() &&
                  Producer.Value.Offset == ProducerTargetVA &&
                  Producer.Value.Provenance == Provenance &&
                  Producer.Value.AddressOwnerVA == OwnerVA;
      }
      if (!Matches)
        continue;
      if (Exact)
        return false;
      Exact = &Occurrence;
    }
    return Exact != nullptr;
  };
  auto exactScalarProducer = [&](const JumpTableValueOccurrence &Producer,
                                 uint64_t Expected) {
    if (Producer.Addr == InvalidVA || Producer.Seq < 0)
      return false;
    const LowOp *Op = exactOpAt(Producer.Addr, Producer.Seq);
    if (!Op)
      return false;
    const NdVar *Literal = nullptr;
    int LiteralInput = -1;
    if (Producer.DefinedAtPoint) {
      if (Op->Opcode != NdOp::COPY || Op->NumInputs < 1 ||
          Op->Output != Producer.Value)
        return false;
      Literal = &Op->Inputs[0];
      LiteralInput = 0;
    } else {
      if (!consumeWork(Op->NumInputs))
        return false;
      for (int Input = 0; Input < Op->NumInputs; ++Input)
        if (Op->Inputs[Input] == Producer.Value) {
          if (Literal)
            return false;
          Literal = &Op->Inputs[Input];
          LiteralInput = Input;
        }
    }
    if (!Literal || !Literal->isConst() || Literal->Size == 0 ||
        Literal->Size > sizeof(uint64_t) ||
        (Literal->Provenance != ConstantAddressProvenance::Unknown &&
         Literal->Provenance != ConstantAddressProvenance::Scalar))
      return false;
    const unsigned Bits = static_cast<unsigned>(Literal->Size) * 8;
    const uint64_t Mask = Bits == 64 ? std::numeric_limits<uint64_t>::max()
                                     : (uint64_t{1} << Bits) - 1;
    if ((Literal->Offset & Mask) != Expected)
      return false;
    if (!consumeWork(RelocatedInstructionAddressOccurrences.size()))
      return false;
    return std::none_of(
        RelocatedInstructionAddressOccurrences.begin(),
        RelocatedInstructionAddressOccurrences.end(),
        [&](const RelocatedInstructionAddressOccurrence &Occurrence) {
          return Occurrence.InstructionAddr == Op->Addr &&
                 Occurrence.OpSeq == Op->Seq &&
                 (Occurrence.DefinesOutput ||
                  Occurrence.InputIndex == LiteralInput);
        });
  };
  auto isAuthenticatedMemcpyCall = [&](const LowOp &Op) {
    if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 || !Op.Inputs[0].isConst())
      return false;
    const va_t Target = static_cast<va_t>(Op.Inputs[0].Offset);
    if (!consumeWork(CurrentImg->Imports.size()) ||
        !consumeWork(
            orderedSetLookupWork(CurrentImg->ImportStubIndices.size())))
      return false;
    if (const Import *Imp = CurrentImg->findImportAt(Target)) {
      if (!consumeProduct(Imp->Name.size(), 2) || !consumeWork(10))
        return false;
      if (libc::isMemCopyName(Imp->Name))
        return true;
    }
    if (!consumeWork(CurrentImg->Symbols.size()))
      return false;
    if (const Symbol *Sym =
            indexedSymbolAt(*CurrentImg, Target, ExecutableCodeOwners)) {
      if (!consumeProduct(Sym->Name.size(), 2) || !consumeWork(10))
        return false;
      if (libc::isMemCopyName(Sym->Name))
        return true;
    }
    if (!consumeProduct(CurrentImg->Relocations.size(), 4))
      return false;
    for (const RelocationEntry &Relocation : CurrentImg->Relocations) {
      if ((Relocation.Address != Op.Addr &&
           (Op.Addr == InvalidVA || Relocation.Address != Op.Addr + 1)) ||
          Relocation.SymbolName.empty())
        continue;
      if (!consumeProduct(Relocation.SymbolName.size(), 2) || !consumeWork(10))
        return false;
      if (libc::isMemCopyName(Relocation.SymbolName))
        return true;
    }
    return false;
  };
  for (size_t RoleIndex = 0; RoleIndex < Roles.size(); ++RoleIndex) {
    if (!consumeWork())
      return false;
    RoleState &State = Roles[RoleIndex];
    const JumpTableLoadRole &Role = *State.Role;
    if (State.OriginalCheckedAddress)
      continue;
    const JumpTableFrameStorageRole &FrameStorage = Role.FrameStorage;
    const JumpTableDisplacedAddressRole &Displaced = Role.DisplacedAddress;
    if (Displaced.RuntimeBaseUse.Value.Size != 0) {
      const LowOp *RuntimeAdd = exactOpAt(Displaced.RuntimeBaseUse.Addr,
                                          Displaced.RuntimeBaseUse.Seq);
      const LowOp *CompleteAdd = exactOpAt(Displaced.CompleteAddress.Addr,
                                           Displaced.CompleteAddress.Seq);
      const uint16_t PointerSize = CurrentImg->getPointerSize();
      if (!RuntimeAdd || !CompleteAdd || RuntimeAdd == CompleteAdd ||
          RuntimeAdd->Opcode != NdOp::INT_ADD || RuntimeAdd->NumInputs < 2 ||
          RuntimeAdd->Output.Size != PointerSize ||
          CompleteAdd->Opcode != NdOp::INT_ADD || CompleteAdd->NumInputs < 2 ||
          (CompleteAdd->Output.Size != PointerSize &&
           !(hasMIPS32BitAddressIn64BitGPR(CurrentImg->Arch) &&
             CompleteAdd->Output.Size == sizeof(uint64_t))) ||
          !sameVar(guestAddressView(CompleteAdd->Output),
                   guestAddressView(Displaced.CompleteAddress.Value)))
        return false;

      int BaseSide = -1;
      for (int Side = 0; Side < 2; ++Side)
        if (sameVar(guestAddressView(RuntimeAdd->Inputs[Side]),
                    guestAddressView(Displaced.RuntimeBaseUse.Value))) {
          if (BaseSide >= 0)
            return false;
          BaseSide = Side;
        }
      if (BaseSide < 0)
        return false;

      const NdVar BaseValue = guestAddressView(RuntimeAdd->Inputs[BaseSide]);
      const NdVar DynamicValue =
          guestAddressView(RuntimeAdd->Inputs[1 - BaseSide]);
      std::vector<size_t> ProofQueries;
      auto BaseQuery =
          pushSingleBaseQuery(AddressQueries, BaseValue, *RuntimeAdd,
                              Displaced.ExpectedRuntimeBase, BaseValue.Size);
      if (!BaseQuery || !pushIndex(ProofQueries, *BaseQuery))
        return false;

      if (!consumeWork(State.DynamicAlternatives.size()))
        return false;
      const bool LocallyAuthenticatedIndex = std::any_of(
          State.DynamicAlternatives.begin(), State.DynamicAlternatives.end(),
          [&](const JumpTableValueOccurrence &Alternative) {
            return localCopyChainMatchesUse(Alternative, DynamicValue,
                                            *RuntimeAdd);
          });
      if (!LocallyAuthenticatedIndex) {
        auto IndexQuery = pushQuery(AddressQueries, DynamicValue, *RuntimeAdd,
                                    State.DynamicAlternatives);
        if (!IndexQuery || !pushIndex(ProofQueries, *IndexQuery))
          return false;
      }

      int ValueSide = -1;
      int ConstantSide = -1;
      for (int Side = 0; Side < 2; ++Side)
        if (CompleteAdd->Inputs[Side].isConst()) {
          if (ConstantSide >= 0)
            return false;
          ConstantSide = Side;
          ValueSide = 1 - Side;
        }
      if (ValueSide < 0 || ConstantSide < 0 ||
          CompleteAdd->Inputs[ConstantSide].Provenance !=
              ConstantAddressProvenance::Scalar)
        return false;
      const std::optional<int64_t> Delta = stackSignedDelta(
          CompleteAdd->Inputs[ConstantSide], CompleteAdd->Output.Size);
      const std::optional<va_t> ExpectedTable =
          checkedVAOffset(Displaced.ExpectedRuntimeBase, Displaced.ByteAddend);
      if (!Delta || *Delta != Displaced.ByteAddend || !ExpectedTable ||
          Role.AllowedBases.size() != 1 ||
          Role.AllowedBases.front() != *ExpectedTable)
        return false;

      const JumpTableValueOccurrence InnerAddress{
          guestAddressView(RuntimeAdd->Output), RuntimeAdd->Addr,
          RuntimeAdd->Seq, /*DefinedAtPoint=*/true};
      const NdVar FinalBase = guestAddressView(CompleteAdd->Inputs[ValueSide]);
      if (!localCopyChainMatchesUse(InnerAddress, FinalBase, *CompleteAdd)) {
        auto FinalBaseQuery =
            pushQuery(AddressQueries, FinalBase, *CompleteAdd,
                      llvm::ArrayRef<JumpTableValueOccurrence>(InnerAddress));
        if (!FinalBaseQuery || !pushIndex(ProofQueries, *FinalBaseQuery))
          return false;
      }
      if (!ensureAppendCapacity(AddressProofs) || !consumeWork(3))
        return false;
      AddressProofs.push_back(
          {RoleIndex,
           CompleteAdd,
           {guestAddressView(CompleteAdd->Output), CompleteAdd->Addr,
            CompleteAdd->Seq, /*DefinedAtPoint=*/true},
           {DynamicValue, RuntimeAdd->Addr, RuntimeAdd->Seq,
            /*DefinedAtPoint=*/false},
           std::move(ProofQueries)});
      continue;
    }
    if (FrameStorage.RuntimeBase.Use.Value.Size != 0) {
      const JumpTableValueOccurrence &RuntimeUse = FrameStorage.RuntimeBase.Use;
      const LowOp *RuntimeAdd = exactOpAt(RuntimeUse.Addr, RuntimeUse.Seq);
      const JumpTableValueOccurrence &CompleteAddress =
          FrameStorage.CompleteAddress;
      const LowOp *CompleteAdd =
          exactOpAt(CompleteAddress.Addr, CompleteAddress.Seq);
      if (!RuntimeAdd || !CompleteAdd || RuntimeAdd->Opcode != NdOp::INT_ADD ||
          RuntimeAdd->NumInputs < 2 ||
          !sameVar(guestAddressView(CompleteAdd->Output),
                   guestAddressView(CompleteAddress.Value)))
        return false;

      int BaseSide = -1;
      for (int Side = 0; Side < 2; ++Side)
        if (sameVar(guestAddressView(RuntimeAdd->Inputs[Side]),
                    guestAddressView(RuntimeUse.Value))) {
          if (BaseSide >= 0)
            return false;
          BaseSide = Side;
        }
      if (BaseSide < 0)
        return false;
      const NdVar DynamicValue =
          guestAddressView(RuntimeAdd->Inputs[1 - BaseSide]);
      if (!consumeWork(State.DynamicAlternatives.size()))
        return false;
      const bool LocallyAuthenticatedIndex = std::any_of(
          State.DynamicAlternatives.begin(), State.DynamicAlternatives.end(),
          [&](const JumpTableValueOccurrence &Alternative) {
            return localCopyChainMatchesUse(Alternative, DynamicValue,
                                            *RuntimeAdd);
          });
      std::vector<size_t> ProofQueries;
      if (!consumeWork(2))
        return false;
      if (!LocallyAuthenticatedIndex) {
        auto IndexQuery = pushQuery(AddressQueries, DynamicValue, *RuntimeAdd,
                                    State.DynamicAlternatives);
        if (!IndexQuery)
          return false;
        if (!pushIndex(ProofQueries, *IndexQuery))
          return false;
      }

      const TargetRegInfo &TRI = getTargetRegInfo(CurrentImg->Arch);
      const llvm::ArrayRef<uint64_t> IntParamRegs =
          TRI.integerParamRegs(CurrentImg->abiFormat());
      const uint16_t PointerSize = CurrentImg->getPointerSize();
      std::vector<JumpTableValueOccurrence> StoreWriters;
      std::vector<JumpTableValueOccurrence> MemcpyWriters;
      if (!consumeWork(4))
        return false;
      size_t SourcePieceCount = 0;
      for (const JumpTableFrameInitializerChunk &Initializer :
           FrameStorage.Initializers) {
        if (!consumeWork())
          return false;
        const JumpTableFrameAddressUse &Destination = Initializer.Destination;
        const LowOp *DestinationUse =
            exactOpAt(Destination.Use.Addr, Destination.Use.Seq);
        if (!DestinationUse)
          return false;
        bool ExplicitUse = false;
        if (!consumeWork(DestinationUse->NumInputs))
          return false;
        for (int InputIndex = 0; InputIndex < DestinationUse->NumInputs;
             ++InputIndex)
          ExplicitUse |=
              sameVar(guestAddressView(DestinationUse->Inputs[InputIndex]),
                      guestAddressView(Destination.Use.Value));
        const bool ImplicitFirstCallArgument =
            DestinationUse->Opcode == NdOp::CALL &&
            Destination.Use.Value.isReg() && !IntParamRegs.empty() &&
            Destination.Use.Value.Offset == IntParamRegs.front();
        if (!ExplicitUse && !ImplicitFirstCallArgument)
          return false;
        auto FrameQuery = pushQuery(
            AddressQueries, guestAddressView(RuntimeUse.Value), *RuntimeAdd,
            llvm::ArrayRef<JumpTableValueOccurrence>(Destination.Use));
        if (!FrameQuery)
          return false;
        JumpTableValueQuery &Query = AddressQueries[*FrameQuery];
        Query.Relation = JumpTableValueRelation::SameCanonicalFrameAddress;
        Query.FrameByteAddend = FrameStorage.RuntimeBase.ByteAddend;
        Query.AlternativeFrameByteAddend = Destination.ByteAddend;
        if (!pushIndex(ProofQueries, *FrameQuery))
          return false;

        const LowOp *Writer =
            exactOpAt(Initializer.Writer.Addr, Initializer.Writer.Seq);
        if (!Writer)
          return false;
        if (Initializer.IsMemcpy) {
          if (!isAuthenticatedMemcpyCall(*Writer) ||
              Initializer.StoredValue.Value.Size != 0 ||
              Initializer.SourceAddress.Value.Size == 0 ||
              Initializer.Length.Value.Size == 0 ||
              Initializer.Length.Value.Size > sizeof(uint64_t) ||
              !exactScalarProducer(Initializer.LengthProducer,
                                   Initializer.ByteCount) ||
              Initializer.StaticSourceAddress == InvalidVA ||
              !exactAddressProducer(Initializer.StaticSourceProducer,
                                    Initializer.StaticSourceFieldVA,
                                    Initializer.StaticSourceProducerTargetVA,
                                    Initializer.StaticSourceAddress,
                                    Initializer.StaticSourceProvenance,
                                    Initializer.StaticSourceOwnerVA) ||
              !Initializer.StaticSources.empty())
            return false;
          if (!consumeImmutableDataSpanQuery() ||
              !exactImmutableDataSpanOwner(
                  *CurrentImg, Initializer.StaticSourceAddress,
                  Initializer.ByteCount, Initializer.StaticSourceOwnerVA))
            return false;
          const unsigned LengthBits =
              static_cast<unsigned>(Initializer.Length.Value.Size) * 8;
          if (LengthBits < 64 &&
              Initializer.ByteCount >= (uint64_t{1} << LengthBits))
            return false;
          const LowOp *SourceUse = exactOpAt(Initializer.SourceAddress.Addr,
                                             Initializer.SourceAddress.Seq);
          const LowOp *LengthUse =
              exactOpAt(Initializer.Length.Addr, Initializer.Length.Seq);
          if (!SourceUse || !LengthUse)
            return false;
          const JumpTableValueOccurrence SourceAlternative{
              NdVar::dataAddress(Initializer.StaticSourceAddress,
                                 Initializer.SourceAddress.Value.Size,
                                 Initializer.StaticSourceOwnerVA),
              InvalidVA, -1, /*DefinedAtPoint=*/false};
          auto SourceQuery = pushQuery(
              AddressQueries, Initializer.SourceAddress.Value, *SourceUse,
              llvm::ArrayRef<JumpTableValueOccurrence>(SourceAlternative));
          auto LengthQuery =
              pushQuery(AddressQueries, Initializer.Length.Value, *LengthUse,
                        llvm::ArrayRef<JumpTableValueOccurrence>(
                            Initializer.LengthProducer),
                        /*AllowZeroExtension=*/true);
          if (!SourceQuery || !LengthQuery)
            return false;
          AddressQueries[*SourceQuery].RequireExactAddressOwner = true;
          // Register ABIs expose the memcpy operands as implicit register uses
          // at the exact CALL point.  A stack ABI instead records the STORE
          // value uses; bind all three outgoing cells to this CALL's current
          // SP epoch with all-path reaching-memory equality.
          const bool RegisterArguments =
              Destination.Use.Addr == Writer->Addr &&
              Destination.Use.Seq == Writer->Seq &&
              Initializer.SourceAddress.Addr == Writer->Addr &&
              Initializer.SourceAddress.Seq == Writer->Seq &&
              Initializer.Length.Addr == Writer->Addr &&
              Initializer.Length.Seq == Writer->Seq;
          if (RegisterArguments) {
            if (IntParamRegs.size() < 3 || !Destination.Use.Value.isReg() ||
                !Initializer.SourceAddress.Value.isReg() ||
                !Initializer.Length.Value.isReg() ||
                Destination.Use.Value.Offset != IntParamRegs[0] ||
                Initializer.SourceAddress.Value.Offset != IntParamRegs[1] ||
                Initializer.Length.Value.Offset != IntParamRegs[2])
              return false;
          } else {
            if (CurrentImg->Arch != Arch::X86 ||
                DestinationUse->Opcode != NdOp::STORE ||
                SourceUse->Opcode != NdOp::STORE ||
                LengthUse->Opcode != NdOp::STORE)
              return false;
            if (PointerSize == 0 || PointerSize > sizeof(uint64_t) ||
                !TRI.isStackPointer(TRI.StackPointer))
              return false;
            const std::array<JumpTableValueOccurrence, 3> Arguments = {
                Destination.Use, Initializer.SourceAddress, Initializer.Length};
            for (size_t ArgumentIndex = 0; ArgumentIndex < Arguments.size();
                 ++ArgumentIndex) {
              if (ArgumentIndex >
                  static_cast<size_t>(std::numeric_limits<int64_t>::max()) /
                      PointerSize)
                return false;
              auto ArgumentQuery =
                  pushQuery(AddressQueries,
                            NdVar::reg(TRI.StackPointer, PointerSize), *Writer,
                            llvm::ArrayRef<JumpTableValueOccurrence>(
                                Arguments[ArgumentIndex]));
              if (!ArgumentQuery)
                return false;
              JumpTableValueQuery &Arg = AddressQueries[*ArgumentQuery];
              Arg.Relation = JumpTableValueRelation::FrameMemoryMatches;
              Arg.FrameByteAddend = static_cast<int64_t>(ArgumentIndex) *
                                    static_cast<int64_t>(PointerSize);
              Arg.FrameMemorySize = PointerSize;
              if (!consumeWork(5))
                return false;
              Arg.AlternativeFrameValueOffsets = {0};
              if (!pushIndex(ProofQueries, *ArgumentQuery))
                return false;
            }
          }
          if (!pushIndex(ProofQueries, *SourceQuery) ||
              !pushIndex(ProofQueries, *LengthQuery))
            return false;
          if (!ensureAppendCapacity(MemcpyWriters) || !consumeWork())
            return false;
          MemcpyWriters.push_back(Initializer.Writer);
          continue;
        }

        if (Writer->Opcode != NdOp::STORE || Writer->NumInputs < 2 ||
            Initializer.StoredValue.Value.Size == 0 ||
            Initializer.ByteCount != Initializer.StoredValue.Value.Size ||
            !sameVar(Initializer.Destination.Use.Value, Writer->Inputs[0]) ||
            !sameVar(Initializer.StoredValue.Value, Writer->Inputs[1]) ||
            Initializer.StaticSourceAddress == InvalidVA ||
            Initializer.StaticSources.empty())
          return false;
        if (SourcePieceCount > MaxProofQueries ||
            Initializer.StaticSources.size() >
                MaxProofQueries - SourcePieceCount) {
          Complete = false;
          return false;
        }
        SourcePieceCount += Initializer.StaticSources.size();
        std::vector<std::pair<va_t, va_t>> SourceRanges;
        if (!consumeWork(2))
          return false;
        for (const auto &Source : Initializer.StaticSources) {
          if (!consumeWork())
            return false;
          const LowOp *SourceLoad =
              exactOpAt(Source.Value.Addr, Source.Value.Seq);
          const bool ExactSourceProducer = exactAddressProducer(
              Source.StaticAddressProducer, Source.StaticAddressFieldVA,
              Source.StaticAddressProducerTargetVA, Source.StaticAddress,
              Source.StaticAddressProvenance, Source.StaticAddressOwnerVA);
          if (!SourceLoad || SourceLoad->Opcode != NdOp::LOAD ||
              SourceLoad->NumInputs < 1 ||
              !sameVar(SourceLoad->Output, Source.Value.Value) ||
              Source.ByteCount == 0 ||
              Source.ByteCount != Source.Value.Value.Size ||
              Source.StaticAddress == InvalidVA ||
              Source.StaticAddressProvenance !=
                  ConstantAddressProvenance::DataAddress ||
              Source.StaticAddressOwnerVA == InvalidVA ||
              !ExactSourceProducer ||
              Source.StaticAddress > InvalidVA - Source.ByteCount)
            return false;
          if (!consumeImmutableDataSpanQuery() ||
              !exactImmutableDataSpanOwner(*CurrentImg, Source.StaticAddress,
                                           Source.ByteCount,
                                           Source.StaticAddressOwnerVA) ||
              !consumeRelocatedOwnerQuery() ||
              !CurrentImg->relocatedTargetBelongsToOwner(
                  Source.StaticAddress, Source.StaticAddressOwnerVA,
                  ExecutableCodeOwners))
            return false;
          const NdVar &SourceAddress =
              SourceLoad->Inputs[SourceLoad->NumInputs >= 2 ? 1 : 0];
          if (!sameVar(SourceAddress, Source.Address.Value) ||
              Source.Address.DefinedAtPoint ||
              Source.Address.Addr != SourceLoad->Addr ||
              Source.Address.Seq != SourceLoad->Seq)
            return false;
          const JumpTableValueOccurrence SourceAddressAlternative{
              NdVar::dataAddress(Source.StaticAddress, SourceAddress.Size,
                                 Source.StaticAddressOwnerVA),
              InvalidVA, -1, /*DefinedAtPoint=*/false};
          auto AddressQuery =
              pushQuery(AddressQueries, SourceAddress, *SourceLoad,
                        llvm::ArrayRef<JumpTableValueOccurrence>(
                            SourceAddressAlternative));
          auto DependencyQuery =
              pushQuery(AddressQueries, Initializer.StoredValue.Value, *Writer,
                        llvm::ArrayRef<JumpTableValueOccurrence>(Source.Value));
          if (!AddressQuery || !DependencyQuery)
            return false;
          AddressQueries[*AddressQuery].RequireExactAddressOwner = true;
          AddressQueries[*DependencyQuery].Relation =
              JumpTableValueRelation::MayDepend;
          if (!pushIndex(ProofQueries, *AddressQuery) ||
              !pushIndex(ProofQueries, *DependencyQuery))
            return false;
          if (!ensureAppendCapacity(SourceRanges) || !consumeWork())
            return false;
          SourceRanges.emplace_back(Source.StaticAddress,
                                    Source.StaticAddress + Source.ByteCount);
        }
        if (!consumeSortWork(SourceRanges.size(), /*ComparisonWork=*/2))
          return false;
        std::sort(SourceRanges.begin(), SourceRanges.end());
        va_t Expected = Initializer.StaticSourceAddress;
        if (Initializer.ByteCount > InvalidVA - Expected)
          return false;
        const va_t ExpectedEnd = Expected + Initializer.ByteCount;
        for (const auto &[Begin, End] : SourceRanges) {
          if (!consumeWork())
            return false;
          if (Begin != Expected || End <= Begin || End > ExpectedEnd)
            return false;
          Expected = End;
        }
        if (Expected != ExpectedEnd)
          return false;
        if (!ensureAppendCapacity(StoreWriters) || !consumeWork())
          return false;
        StoreWriters.push_back(Initializer.Writer);
      }
      if (StoreWriters.size() >
          std::numeric_limits<size_t>::max() - MemcpyWriters.size()) {
        Complete = false;
        return false;
      }
      const size_t WriterCount = StoreWriters.size() + MemcpyWriters.size();
      if (Info.PhysicalCapacity == 0 || Info.EntrySize == 0 || WriterCount == 0)
        return false;
      const uint64_t PhysicalStride =
          Info.EntryStride != 0 ? Info.EntryStride : Info.EntrySize;
      if (PhysicalStride < Info.EntrySize)
        return false;
      if (WriterCount > MaxProofQueries ||
          Info.PhysicalCapacity > MaxProofQueries / WriterCount ||
          Info.PhysicalCapacity > MaxProofQueries ||
          AddressQueries.size() > MaxProofQueries - Info.PhysicalCapacity) {
        Complete = false;
        return false;
      }
      for (uint32_t Slot = 0; Slot < Info.PhysicalCapacity; ++Slot) {
        if (!consumeWork())
          return false;
        if (Slot != 0 &&
            PhysicalStride >
                static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) /
                    Slot)
          return false;
        const uint64_t SlotDelta = uint64_t{Slot} * PhysicalStride;
        if (SlotDelta >
            static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
          return false;
        const std::optional<int64_t> FrameDelta = stackCheckedOffset(
            FrameStorage.RuntimeBase.ByteAddend,
            static_cast<int64_t>(SlotDelta), /*Subtract=*/false);
        if (!FrameDelta)
          return false;
        auto MemoryQuery =
            pushQuery(AddressQueries, guestAddressView(RuntimeUse.Value),
                      *State.Load, llvm::ArrayRef<JumpTableValueOccurrence>());
        if (!MemoryQuery)
          return false;
        JumpTableValueQuery &Memory = AddressQueries[*MemoryQuery];
        Memory.Relation = JumpTableValueRelation::AuthenticatedFrameMemory;
        Memory.FrameByteAddend = *FrameDelta;
        Memory.FrameAddressUseAddr = RuntimeUse.Addr;
        Memory.FrameAddressUseSeq = RuntimeUse.Seq;
        Memory.FrameMemorySize = Info.EntrySize;
        if (!consumeProduct(StoreWriters.size(), 3) || !consumeWork(2) ||
            !consumeProduct(MemcpyWriters.size(), 3) || !consumeWork(2))
          return false;
        Memory.AuthenticatedFrameStoreWriters = StoreWriters;
        Memory.AuthenticatedFrameMemcpyWriters = MemcpyWriters;
        if (!pushIndex(ProofQueries, *MemoryQuery))
          return false;
      }

      JumpTableValueOccurrence InnerAddress{
          guestAddressView(RuntimeAdd->Output), RuntimeAdd->Addr,
          RuntimeAdd->Seq, /*DefinedAtPoint=*/true};
      const bool CompleteIsInner =
          CompleteAdd == RuntimeAdd &&
          sameVar(guestAddressView(CompleteAdd->Output), InnerAddress.Value);
      if (CompleteIsInner) {
        if (FrameStorage.RuntimeBase.ByteAddend != 0)
          return false;
      } else {
        if ((CompleteAdd->Opcode != NdOp::INT_ADD &&
             CompleteAdd->Opcode != NdOp::INT_SUB) ||
            CompleteAdd->NumInputs < 2)
          return false;
        int ValueSide = -1;
        int ConstantSide = -1;
        if (CompleteAdd->Opcode == NdOp::INT_SUB) {
          if (!CompleteAdd->Inputs[1].isConst())
            return false;
          ValueSide = 0;
          ConstantSide = 1;
        } else {
          for (int Side = 0; Side < 2; ++Side)
            if (CompleteAdd->Inputs[Side].isConst()) {
              if (ConstantSide >= 0)
                return false;
              ConstantSide = Side;
              ValueSide = 1 - Side;
            }
        }
        if (ValueSide < 0 || ConstantSide < 0 ||
            CompleteAdd->Inputs[ConstantSide].Provenance !=
                ConstantAddressProvenance::Scalar)
          return false;
        const std::optional<int64_t> RawDelta = stackSignedDelta(
            CompleteAdd->Inputs[ConstantSide], CompleteAdd->Output.Size);
        if (!RawDelta)
          return false;
        const std::optional<int64_t> EffectiveDelta = stackCheckedOffset(
            0, *RawDelta, CompleteAdd->Opcode == NdOp::INT_SUB);
        if (!EffectiveDelta ||
            *EffectiveDelta != FrameStorage.RuntimeBase.ByteAddend)
          return false;
        const NdVar FinalBase =
            guestAddressView(CompleteAdd->Inputs[ValueSide]);
        if (!localCopyChainMatchesUse(InnerAddress, FinalBase, *CompleteAdd)) {
          auto FinalBaseQuery =
              pushQuery(AddressQueries, FinalBase, *CompleteAdd,
                        llvm::ArrayRef<JumpTableValueOccurrence>(InnerAddress));
          if (!FinalBaseQuery)
            return false;
          if (!pushIndex(ProofQueries, *FinalBaseQuery))
            return false;
        }
      }
      if (!ensureAppendCapacity(AddressProofs) || !consumeWork(3))
        return false;
      AddressProofs.push_back(
          {RoleIndex,
           CompleteAdd,
           {guestAddressView(CompleteAdd->Output), CompleteAdd->Addr,
            CompleteAdd->Seq, /*DefinedAtPoint=*/true},
           {DynamicValue, RuntimeAdd->Addr, RuntimeAdd->Seq,
            /*DefinedAtPoint=*/false},
           std::move(ProofQueries)});
      continue;
    }
    if (Role.IsLiteralCoordinate) {
      const uint64_t PhysicalStride =
          Info.EntryStride != 0 ? Info.EntryStride : Info.EntrySize;
      if (PhysicalStride == 0 ||
          Role.LiteralCoordinate >= Info.PhysicalCapacity ||
          (Role.LiteralCoordinate != 0 &&
           PhysicalStride >
               (InvalidVA - Info.BaseAddr) / Role.LiteralCoordinate))
        return false;
      const va_t SlotAddress =
          Info.BaseAddr + uint64_t{Role.LiteralCoordinate} * PhysicalStride;
      if (!ensureAppendCapacity(AddressProofs) || !consumeWork(3))
        return false;
      AddressProofs.push_back(
          {RoleIndex,
           State.Load,
           {NdVar::address(SlotAddress, GuestPointerSize), InvalidVA, -1,
            /*DefinedAtPoint=*/false},
           Role.Indices.front(),
           {}});
      continue;
    }
    if (Role.HasBaseSelect) {
      auto TrueQuery = pushSingleBaseQuery(
          AddressQueries, State.Select->Inputs[1], *State.Select, Role.TrueBase,
          State.Select->Inputs[1].Size);
      auto FalseQuery = pushSingleBaseQuery(
          AddressQueries, State.Select->Inputs[2], *State.Select,
          Role.FalseBase, State.Select->Inputs[2].Size);
      if (!TrueQuery || !FalseQuery)
        return false;
      if (!ensureAppendCapacity(State.SelectQueries, 2) || !consumeWork(2))
        return false;
      State.SelectQueries = {*TrueQuery, *FalseQuery};
    } else if (Role.HasBaseMaskBlend) {
      const int PositiveOrSide = Role.PositiveBlendInputSide;
      const int NegativeOrSide = 1 - PositiveOrSide;
      const int PositiveBaseSide = Role.PositiveBaseInputSide;
      const int NegativeBaseSide = Role.NegativeBaseInputSide;
      auto PositiveOr = pushQuery(
          AddressQueries, State.Blend->Inputs[PositiveOrSide], *State.Blend,
          llvm::ArrayRef<JumpTableValueOccurrence>(Role.PositiveBlendArm));
      auto NegativeOr = pushQuery(
          AddressQueries, State.Blend->Inputs[NegativeOrSide], *State.Blend,
          llvm::ArrayRef<JumpTableValueOccurrence>(Role.NegativeBlendArm));
      auto PositiveBase = pushSingleBaseQuery(
          AddressQueries, State.PositiveAnd->Inputs[PositiveBaseSide],
          *State.PositiveAnd, Role.TrueBase,
          State.PositiveAnd->Inputs[PositiveBaseSide].Size);
      auto PositiveMask = pushQuery(
          AddressQueries, State.PositiveAnd->Inputs[1 - PositiveBaseSide],
          *State.PositiveAnd,
          llvm::ArrayRef<JumpTableValueOccurrence>(Role.PositiveMask));
      auto NegativeBase = pushSingleBaseQuery(
          AddressQueries, State.NegativeAnd->Inputs[NegativeBaseSide],
          *State.NegativeAnd, Role.FalseBase,
          State.NegativeAnd->Inputs[NegativeBaseSide].Size);
      auto NegativeMask = pushQuery(
          AddressQueries, State.NegativeAnd->Inputs[1 - NegativeBaseSide],
          *State.NegativeAnd,
          llvm::ArrayRef<JumpTableValueOccurrence>(Role.NegativeMask));
      auto Complement = pushQuery(
          AddressQueries, State.NegativeMask->Inputs[0], *State.NegativeMask,
          llvm::ArrayRef<JumpTableValueOccurrence>(Role.PositiveMask));
      auto BooleanCondition =
          BooleanAlternatives.empty()
              ? std::optional<size_t>{}
              : pushQuery(AddressQueries, State.PositiveMask->Inputs[0],
                          *State.PositiveMask, BooleanAlternatives,
                          /*AllowZeroExtension=*/true,
                          /*AllowSignExtension=*/false);
      if (!PositiveOr || !NegativeOr || !PositiveBase || !PositiveMask ||
          !NegativeBase || !NegativeMask || !Complement || !BooleanCondition)
        return false;
      if (!ensureAppendCapacity(State.SelectQueries, 8) || !consumeWork(8))
        return false;
      State.SelectQueries = {*PositiveOr,   *NegativeOr,      *PositiveBase,
                             *PositiveMask, *NegativeBase,    *NegativeMask,
                             *Complement,   *BooleanCondition};
    }
    const NdVar &LoadAddress =
        State.Load->Inputs[State.Load->NumInputs >= 2 ? 1 : 0];
    const NdVar GuestLoadAddress = guestAddressView(LoadAddress);
    auto canFormLoadAddress = [&](const LowOp &Add) {
      return Add.Opcode == NdOp::INT_ADD && Add.NumInputs >= 2 &&
             (Add.Output.isReg() || Add.Output.isTemp()) &&
             guestAddressView(Add.Output).Size == GuestLoadAddress.Size;
    };
    auto collectAddressProofs = [&](const LowOp &Add,
                                    std::vector<JumpTableValueQuery> &Queries,
                                    std::vector<AddressProof> &Proofs) {
      // When one order's dynamic operand already is an authenticated index
      // occurrence through the local copy chain, the other order would ask
      // whether that index is the table base: the resolver must rebuild the
      // whole index to answer what cannot hold (a loop-carried token in
      // bash's lexer spent the candidate account there).  Prove the
      // authenticated order alone.
      std::array<bool, 2> LocalIndex{false, false};
      if (!consumeWork(2 * State.DynamicAlternatives.size()))
        return false;
      for (int BaseSide = 0; BaseSide < 2; ++BaseSide) {
        const NdVar DynamicValue = guestAddressView(Add.Inputs[1 - BaseSide]);
        LocalIndex[BaseSide] = std::any_of(
            State.DynamicAlternatives.begin(), State.DynamicAlternatives.end(),
            [&](const JumpTableValueOccurrence &Alternative) {
              return localCopyChainMatchesUse(Alternative, DynamicValue, Add);
            });
      }
      const bool AnyLocalIndex = LocalIndex[0] || LocalIndex[1];
      for (int BaseSide = 0; BaseSide < 2; ++BaseSide) {
        if (AnyLocalIndex && !LocalIndex[BaseSide])
          continue;
        const NdVar &RawBaseValue = Add.Inputs[BaseSide];
        const NdVar &RawDynamicValue = Add.Inputs[1 - BaseSide];
        // x86 LowIR uses the wide physical register container for address
        // arithmetic even in a 32-bit guest.  Only the low guest-pointer
        // lane participates in the effective address; requiring the
        // synthetic high lane to match a 32-bit SELECT/index occurrence
        // rejects valid i386 GOTOFF/CMOV tables.  Keep the exact occurrence
        // and lane proof, but query the architectural address view.
        const NdVar BaseValue = guestAddressView(RawBaseValue);
        const NdVar DynamicValue = guestAddressView(RawDynamicValue);
        if (!consumeWork(Role.AllowedBases.size()))
          return false;
        if (!Role.HasBaseSelect && !Role.HasBaseMaskBlend &&
            BaseValue.isConst() &&
            std::find(Role.AllowedBases.begin(), Role.AllowedBases.end(),
                      static_cast<va_t>(BaseValue.Offset)) ==
                Role.AllowedBases.end())
          continue;
        if (!consumeProduct(State.SelectQueries.size(), 3) || !consumeWork(2))
          return false;
        std::vector<size_t> ProofQueries;
        ProofQueries.reserve(State.SelectQueries.size());
        ProofQueries.insert(ProofQueries.end(), State.SelectQueries.begin(),
                            State.SelectQueries.end());
        const bool HasBaseMerge = Role.HasBaseSelect || Role.HasBaseMaskBlend;
        auto BaseQuery =
            HasBaseMerge ? pushQuery(Queries, BaseValue, Add,
                                     llvm::ArrayRef<JumpTableValueOccurrence>(
                                         Role.SelectedBase))
                         : pushBaseQuery(Queries, BaseValue, Add,
                                         Role.AllowedBases, BaseValue.Size);
        const bool LocallyAuthenticatedIndex = LocalIndex[BaseSide];
        std::optional<size_t> IndexQuery;
        if (!LocallyAuthenticatedIndex)
          IndexQuery =
              pushQuery(Queries, DynamicValue, Add, State.DynamicAlternatives,
                        Role.AllowZeroExtension, Role.AllowSignExtension);
        if (!BaseQuery || (!LocallyAuthenticatedIndex && !IndexQuery))
          return false;
        if (!pushIndex(ProofQueries, *BaseQuery))
          return false;
        if (IndexQuery) {
          if (!pushIndex(ProofQueries, *IndexQuery))
            return false;
        }
        if (!ensureAppendCapacity(Proofs) || !consumeWork(3))
          return false;
        Proofs.push_back({RoleIndex,
                          &Add,
                          {guestAddressView(Add.Output), Add.Addr, Add.Seq,
                           /*DefinedAtPoint=*/true},
                          {DynamicValue, Add.Addr, Add.Seq,
                           /*DefinedAtPoint=*/false},
                          std::move(ProofQueries)});
      }
      return true;
    };

    // The ADD of the LOAD's own block that gives its address, where the
    // instruction set has no address of two registers.  Nothing in between
    // may be skipped or call, so the LOAD never reads another one's result.
    // Nothing is returned when the work ran out, and null when there is none.
    auto blockProducer = [&]() -> std::optional<const LowOp *> {
      if (!consumeWork(2 * orderedSetLookupWork(Insns.size()) + 4))
        return std::nullopt;
      auto Unit = Insns.upper_bound(State.Load->Addr);
      const auto Block = BlockStarts.upper_bound(State.Load->Addr);
      if (Unit == Insns.begin() || Block == BlockStarts.begin())
        return nullptr;
      const va_t Start = *std::prev(Block);
      NdVar Address = GuestLoadAddress;
      bool BeforeLoad = false;
      do {
        --Unit;
        const InsnRecord &Insn = Unit->second;
        if (!consumeProduct(Insn.Ops.size(), 9) || !consumeWork(3))
          return std::nullopt;
        if (Insn.IsInstructionGuard || Insn.IsCall)
          return nullptr;
        for (const LowOp &Op : llvm::reverse(Insn.Ops)) {
          if (!BeforeLoad) {
            BeforeLoad =
                Op.Addr == State.Load->Addr && Op.Seq == State.Load->Seq;
            continue;
          }
          const NdVar Output = guestAddressView(Op.Output);
          if (!overlaps(Output, Address))
            continue;
          if (!sameVar(Output, Address))
            return nullptr;
          if (Op.Opcode != NdOp::COPY || Op.NumInputs < 1)
            return canFormLoadAddress(Op) ? &Op : nullptr;
          Address = guestAddressView(Op.Inputs[0]);
        }
      } while (BeforeLoad && Unit != Insns.begin() && Unit->first > Start);
      return nullptr;
    };

    // Prove the exact local producer first. A successful proof already covers
    // this LOAD on every path, so unrelated ADDs cannot add evidence for its
    // address. Failed local proofs retain the complete function-wide discovery
    // below, including aliases and CFG merges.
    bool HasLocalProof = false;
    if (!Role.HasBaseSelect && !Role.HasBaseMaskBlend) {
      std::vector<JumpTableValueQuery> LocalQueries;
      std::vector<AddressProof> LocalProofs;
      if (!consumeWork(4) || !consumeWork(orderedSetLookupWork(Insns.size())))
        return false;
      const auto LoadInsn = Insns.find(State.Load->Addr);
      if (LoadInsn != Insns.end() && !LoadInsn->second.IsInstructionGuard) {
        if (!consumeProduct(LoadInsn->second.Ops.size(), 9))
          return false;
        for (const LowOp &Add : LoadInsn->second.Ops) {
          if (!canFormLoadAddress(Add))
            continue;
          const JumpTableValueOccurrence Producer{guestAddressView(Add.Output),
                                                  Add.Addr, Add.Seq, true};
          if (!localCopyChainMatchesUse(Producer, GuestLoadAddress,
                                        *State.Load))
            continue;
          if (!collectAddressProofs(Add, LocalQueries, LocalProofs))
            return false;
        }
      }
      if (LocalProofs.empty()) {
        const std::optional<const LowOp *> Add = blockProducer();
        if (!Add ||
            (*Add && !collectAddressProofs(**Add, LocalQueries, LocalProofs)))
          return false;
      }
      if (!LocalQueries.empty()) {
        bool LocalComplete = true;
        const std::vector<bool> LocalResults = tableValuesMatchAtUses(
            LocalQueries, &LocalComplete, nullptr, InvalidVA, nullptr,
            AggregateEvidenceBudget, limits::kMaxJumpTableRoleMatchEvidenceWork,
            nullptr, nullptr,
            limits::kMaxJumpTableLargeExpressionRoleResolverDepth,
            CertifiedEdgeOverrides, UseGroupContext, &QueryScope);
        if (LocalComplete && LocalResults.size() == LocalQueries.size()) {
          for (AddressProof &Proof : LocalProofs) {
            if (!consumeWork() || !consumeWork(Proof.QueryIndices.size()))
              return false;
            const bool Proven =
                std::all_of(Proof.QueryIndices.begin(),
                            Proof.QueryIndices.end(), [&](size_t I) {
                              return I < LocalResults.size() && LocalResults[I];
                            });
            if (!Proven)
              continue;
            if (!ensureAppendCapacity(AddressProofs) || !consumeWork(3))
              return false;
            // These queries completed in the local batch. The final LOAD
            // and address-index checks below still consume this exact witness.
            Proof.QueryIndices.clear();
            AddressProofs.push_back(std::move(Proof));
            HasLocalProof = true;
          }
        }
      }
    }
    if (HasLocalProof)
      continue;
    if (!chargeInsnInventoryScan(/*OperationWork=*/9))
      return false;
    for (const auto &[Addr, Insn] : Insns) {
      (void)Addr;
      if (Insn.IsInstructionGuard)
        continue;
      for (const LowOp &Add : Insn.Ops) {
        if (!canFormLoadAddress(Add))
          continue;
        if (!collectAddressProofs(Add, AddressQueries, AddressProofs))
          return false;
      }
    }
  }
  if (!consumeProduct(Roles.size(), 5) || !consumeWork(2) ||
      !consumeProduct(Roles.size(), 5) || !consumeWork(2))
    return false;
  std::vector<std::vector<JumpTableValueOccurrence>> AddressAlternatives(
      Roles.size());
  std::vector<std::vector<JumpTableValueOccurrence>> AddressIndexAlternatives(
      Roles.size());
  bool AddressQueriesComplete = true;
  std::vector<bool> AddressResults;
  if (!AddressQueries.empty()) {
    AddressResults = tableValuesMatchAtUses(
        AddressQueries, &AddressQueriesComplete, nullptr, InvalidVA, nullptr,
        AggregateEvidenceBudget, limits::kMaxJumpTableRoleMatchEvidenceWork,
        nullptr, nullptr, limits::kMaxJumpTableLargeExpressionRoleResolverDepth,
        CertifiedEdgeOverrides, UseGroupContext, &QueryScope);
    if (!AddressQueriesComplete ||
        AddressResults.size() != AddressQueries.size()) {
      Complete = false;
      return false;
    }
  }
  for (const AddressProof &Proof : AddressProofs) {
    if (!consumeWork())
      return false;
    bool AllQueriesMatch =
        Proof.Add && Proof.RoleIndex < AddressAlternatives.size();
    for (size_t I : Proof.QueryIndices) {
      if (!consumeWork())
        return false;
      if (I >= AddressResults.size() || !AddressResults[I]) {
        AllQueriesMatch = false;
        break;
      }
    }
    if (!AllQueriesMatch)
      continue;
    const JumpTableValueOccurrence &Occurrence = Proof.Address;
    auto &Alternatives = AddressAlternatives[Proof.RoleIndex];
    if (!consumeProduct(Alternatives.size(), 5))
      return false;
    if (std::none_of(Alternatives.begin(), Alternatives.end(),
                     [&](const JumpTableValueOccurrence &Existing) {
                       return Existing.Addr == Occurrence.Addr &&
                              Existing.Seq == Occurrence.Seq &&
                              sameVar(Existing.Value, Occurrence.Value);
                     })) {
      if (!ensureAppendCapacity(Alternatives) || !consumeWork())
        return false;
      Alternatives.push_back(Occurrence);
    }
    auto &IndexAlternatives = AddressIndexAlternatives[Proof.RoleIndex];
    if (!consumeProduct(IndexAlternatives.size(), 5))
      return false;
    if (std::none_of(IndexAlternatives.begin(), IndexAlternatives.end(),
                     [&](const JumpTableValueOccurrence &Existing) {
                       return Existing.Addr == Proof.DynamicIndex.Addr &&
                              Existing.Seq == Proof.DynamicIndex.Seq &&
                              sameVar(Existing.Value, Proof.DynamicIndex.Value);
                     })) {
      if (!ensureAppendCapacity(IndexAlternatives) || !consumeWork())
        return false;
      IndexAlternatives.push_back(Proof.DynamicIndex);
    }
  }
  for (size_t I = 0; I < AddressAlternatives.size(); ++I) {
    if (!consumeWork())
      return false;
    if (!Roles[I].OriginalCheckedAddress && AddressAlternatives[I].empty()) {
      return false;
    }
  }

  // A composite SelectOffset plan names the dynamic operand of one exact
  // address ADD.  The all-path LOAD proof intentionally accepts multiple ADD
  // alternatives for shared/diamond dispatches, but no single one of those
  // Med SSA inputs necessarily dominates the final branch.  Authenticate the
  // detector-recorded byte coordinate only when one address definition and
  // one dynamic input survived the role proof; otherwise clear it so
  // extraction publishes no composite plan and both backends fail closed.
  for (size_t RoleIndex = 0; RoleIndex < Roles.size(); ++RoleIndex) {
    if (!consumeWork())
      return false;
    JumpTableLoadRole &Role = *Roles[RoleIndex].Role;
    if (Role.AddressIndex.Value.Size == 0)
      continue;
    // An original load has no address ADD to choose among: its certificate
    // above bound this coordinate to the load's own index operand.
    if (Roles[RoleIndex].OriginalCheckedAddress)
      continue;
    const auto &Addresses = AddressAlternatives[RoleIndex];
    const auto &Indices = AddressIndexAlternatives[RoleIndex];
    const bool UniqueAndMatching =
        Addresses.size() == 1 && Indices.size() == 1 &&
        Indices.front().Addr == Role.AddressIndex.Addr &&
        Indices.front().Seq == Role.AddressIndex.Seq &&
        sameVar(Indices.front().Value,
                guestAddressView(Role.AddressIndex.Value));
    const JumpTableValueOccurrence RefinedAddressIndex =
        UniqueAndMatching ? Indices.front() : JumpTableValueOccurrence{};
    if (!consumeWork(8))
      return false;
    bool AddressIndexUnchanged = true;
    AddressIndexUnchanged &=
        Role.AddressIndex.Value.Space == RefinedAddressIndex.Value.Space;
    AddressIndexUnchanged &=
        Role.AddressIndex.Value.Offset == RefinedAddressIndex.Value.Offset;
    AddressIndexUnchanged &=
        Role.AddressIndex.Value.Size == RefinedAddressIndex.Value.Size;
    AddressIndexUnchanged &= Role.AddressIndex.Value.Provenance ==
                             RefinedAddressIndex.Value.Provenance;
    AddressIndexUnchanged &= Role.AddressIndex.Value.AddressOwnerVA ==
                             RefinedAddressIndex.Value.AddressOwnerVA;
    AddressIndexUnchanged &= Role.AddressIndex.Addr == RefinedAddressIndex.Addr;
    AddressIndexUnchanged &= Role.AddressIndex.Seq == RefinedAddressIndex.Seq;
    AddressIndexUnchanged &=
        Role.AddressIndex.DefinedAtPoint == RefinedAddressIndex.DefinedAtPoint;
    DomainChanged |= !AddressIndexUnchanged;
    Role.AddressIndex = RefinedAddressIndex;
  }

  // Phase 3: prove that the exact address used by every authenticated LOAD is
  // one of the complete role expressions above.  Passing all alternatives in
  // one query preserves PHI/shared-predecessor merges instead of requiring one
  // arbitrarily selected ADD to dominate every path.
  std::vector<JumpTableValueQuery> LoadQueries;
  std::vector<size_t> LoadQueryRoles;
  if (!consumeWork(4) || !consumeProduct(Roles.size(), 3) || !consumeWork(2))
    return false;
  std::vector<bool> LoadMatches(Roles.size(), false);
  for (size_t RoleIndex = 0; RoleIndex < Roles.size(); ++RoleIndex) {
    if (!consumeWork())
      return false;
    const RoleState &State = Roles[RoleIndex];
    if (State.OriginalCheckedAddress) {
      LoadMatches[RoleIndex] = true;
      continue;
    }
    const NdVar &LoadAddress =
        State.Load->Inputs[State.Load->NumInputs >= 2 ? 1 : 0];
    if (!consumeWork(AddressAlternatives[RoleIndex].size()))
      return false;
    if (std::any_of(AddressAlternatives[RoleIndex].begin(),
                    AddressAlternatives[RoleIndex].end(),
                    [&](const JumpTableValueOccurrence &Alternative) {
                      return localCopyChainMatchesUse(Alternative, LoadAddress,
                                                      *State.Load);
                    })) {
      LoadMatches[RoleIndex] = true;
      continue;
    }
    if (!pushQuery(LoadQueries, guestAddressView(LoadAddress), *State.Load,
                   AddressAlternatives[RoleIndex]))
      return false;
    if (!pushIndex(LoadQueryRoles, RoleIndex))
      return false;
  }
  bool LoadQueriesComplete = true;
  std::vector<bool> LoadResults;
  if (!LoadQueries.empty()) {
    LoadResults = tableValuesMatchAtUses(
        LoadQueries, &LoadQueriesComplete, nullptr, InvalidVA, nullptr,
        AggregateEvidenceBudget, limits::kMaxJumpTableRoleMatchEvidenceWork,
        nullptr, nullptr, limits::kMaxJumpTableLargeExpressionRoleResolverDepth,
        CertifiedEdgeOverrides, UseGroupContext, &QueryScope);
    if (!LoadQueriesComplete || LoadResults.size() != LoadQueries.size()) {
      Complete = false;
      return false;
    }
  }
  if (LoadResults.size() != LoadQueryRoles.size()) {
    Complete = false;
    return false;
  }
  for (size_t I = 0; I < LoadResults.size(); ++I) {
    if (!consumeWork())
      return false;
    if (LoadResults[I])
      LoadMatches[LoadQueryRoles[I]] = true;
  }
  if (!consumeWork(LoadMatches.size()))
    return false;
  if (!std::all_of(LoadMatches.begin(), LoadMatches.end(),
                   [](bool Matched) { return Matched; }))
    return false;

  // Publish relocation-consumer exemptions transactionally from the frame
  // roles that survived reachability pruning and every address/memory proof.
  // A stale source LOAD from a discarded site must not suppress its code roots.
  std::vector<JumpTableValueOccurrence> StorageConsumers;
  if (!consumeWork(2))
    return false;
  for (const RoleState &State : Roles) {
    if (!consumeWork())
      return false;
    for (const JumpTableFrameInitializerChunk &Initializer :
         State.Role->FrameStorage.Initializers) {
      if (!consumeWork())
        return false;
      if (Initializer.IsMemcpy) {
        // The exact CALL source occurrence has already passed source-owner,
        // length, destination-interval, and reaching-value proofs above.  It
        // is therefore a storage consumer just like a direct initializer
        // LOAD; without publishing it, final escape suppression mistakes the
        // memcpy source argument for an observable whole-object escape.
        if (!ensureAppendCapacity(StorageConsumers) || !consumeWork())
          return false;
        StorageConsumers.push_back(Initializer.SourceAddress);
      } else {
        for (const auto &Source : Initializer.StaticSources) {
          if (!consumeWork() || !ensureAppendCapacity(StorageConsumers) ||
              !consumeWork())
            return false;
          StorageConsumers.push_back(Source.Address);
        }
      }
    }
  }
  if (!consumeSortWork(StorageConsumers.size(), /*ComparisonWork=*/5))
    return false;
  std::sort(
      StorageConsumers.begin(), StorageConsumers.end(),
      [](const JumpTableValueOccurrence &A, const JumpTableValueOccurrence &B) {
        return std::tie(A.Addr, A.Seq, A.Value.Space, A.Value.Offset,
                        A.Value.Size) < std::tie(B.Addr, B.Seq, B.Value.Space,
                                                 B.Value.Offset, B.Value.Size);
      });
  if (!consumeProduct(StorageConsumers.size(), 8))
    return false;
  StorageConsumers.erase(
      std::unique(StorageConsumers.begin(), StorageConsumers.end()),
      StorageConsumers.end());
  if (!Complete)
    return false;
  Info.LoadRoles = std::move(WorkingLoadRoles);
  Info.TargetLoads = std::move(WorkingTargetLoads);
  Info.IndexValueAlternatives = std::move(WorkingIndexValueAlternatives);
  Info.IndexValueAtUse = WorkingIndexValueAtUse;
  Info.IndexUseAddr = WorkingIndexUseAddr;
  Info.IndexUseSeq = WorkingIndexUseSeq;
  Info.IndexValueDefinedAtUse = WorkingIndexValueDefinedAtUse;
  Info.TableLoadAddr = WorkingTableLoadAddr;
  Info.TableLoadSeq = WorkingTableLoadSeq;
  Info.AuthenticatedStorageConsumers = std::move(StorageConsumers);
  if (DomainInputsChanged)
    *DomainInputsChanged = DomainChanged;
  return true;
}

std::set<va_t> CFGBuilder::candidateReachableInstructions(
    const InsnRecord &Candidate, const std::vector<va_t> &CandidateTargets,
    const std::set<va_t> &Roots,
    const std::vector<JumpTableStorageRange> &CandidateStorage,
    size_t *GraphWorkBudget, bool *AnalysisComplete,
    const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides,
    bool *ClosedWorldControlFlow, bool UseGroupContext,
    bool RequireCompleteFiniteMembers) const {
  if (UseGroupContext && GuardedGroupProofContext)
    CertifiedEdgeOverrides = CandidateTargets.empty()
                                 ? &GuardedGroupProofContext->EmptyEdges
                                 : &GuardedGroupProofContext->Edges;
  if (AnalysisComplete)
    *AnalysisComplete = false;
  if (ClosedWorldControlFlow)
    *ClosedWorldControlFlow = false;
  if (RequireCompleteFiniteMembers &&
      (!ClosedWorldControlFlow || !CertifiedEdgeOverrides))
    return {};
  if (CertifiedEdgeOverrides) {
    const size_t LookupWork =
        orderedSetLookupWork(CertifiedEdgeOverrides->size());
    if (!Insns.empty() &&
        LookupWork > std::numeric_limits<size_t>::max() / Insns.size()) {
      if (GraphWorkBudget)
        *GraphWorkBudget = 0;
      return {};
    }
    if (!consumeResolverGraphWork(GraphWorkBudget, Insns.size() * LookupWork))
      return {};
  }
  std::vector<ResolverInsnSnapshot> Snapshot;
  if (!copyResolverInsnSnapshots(
          Insns, Snapshot,
          [&](va_t Addr, const auto &Rec) -> const std::vector<va_t> & {
            if (Addr == Candidate.Addr)
              return CandidateTargets;
            if (CertifiedEdgeOverrides) {
              const auto Override = CertifiedEdgeOverrides->find(Addr);
              if (Override != CertifiedEdgeOverrides->end())
                return Override->second;
            }
            return Rec.JumpTableTargets;
          },
          [&](size_t Amount) {
            return consumeResolverGraphWork(GraphWorkBudget, Amount);
          }))
    return {};

  bool GraphComplete = false;
  const ResolverFlowGraph Graph = buildResolverFlowGraph(
      Snapshot, BlockStarts, Roots, DiscoveredCodeRefSources,
      [&](va_t Address, const std::set<va_t> *ActiveOwners) {
        if (ActiveOwners) {
          if (!consumeResolverGraphWork(
                  GraphWorkBudget, orderedSetLookupWork(ActiveOwners->size())))
            return std::optional<bool>{};
        }
        if (ActiveOwners && ActiveOwners->count(Candidate.Addr)) {
          for (const JumpTableStorageRange &Range : CandidateStorage) {
            if (!consumeResolverGraphWork(GraphWorkBudget))
              return std::optional<bool>{};
            if (Range.ownsStorageAddress(Address))
              return std::optional<bool>{true};
          }
        }
        return resolvedJumpTableOwnsStorageAddress(Address, ActiveOwners,
                                                   GraphWorkBudget);
      },
      GraphWorkBudget, &GraphComplete);
  if (!GraphComplete)
    return {};

  bool Closed = false;
  if (ClosedWorldControlFlow) {
    if (!consumeResolverGraphWork(GraphWorkBudget, Graph.Blocks.size()))
      return {};
    Closed = true;
    if (RequireCompleteFiniteMembers) {
      auto Product = [&](size_t Count, size_t Unit) {
        if (Count && Unit > std::numeric_limits<size_t>::max() / Count) {
          if (GraphWorkBudget)
            *GraphWorkBudget = 0;
          return false;
        }
        return consumeResolverGraphWork(GraphWorkBudget, Count * Unit);
      };
      const size_t RootWork = 16 +
                              orderedSetLookupWork(Graph.InsnToBlock.size()) +
                              orderedSetLookupWork(Insns.size());
      const size_t MemberWork =
          16 + orderedSetLookupWork(CertifiedEdgeOverrides->size()) +
          orderedSetLookupWork(Graph.InsnToBlock.size());
      if (!Product(Roots.size(), RootWork) ||
          !Product(Snapshot.size(), MemberWork) ||
          !Product(CandidateTargets.size(), 2))
        return {};
      const auto CandidateEdges = CertifiedEdgeOverrides->find(Candidate.Addr);
      // The narrow finite owner has no conditional code-root admission yet.
      // The ordinary graph may omit a conditional target with no modeled
      // block; that omission cannot establish a complete joint owner.
      Closed = DiscoveredCodeRefSources.empty() &&
               CandidateEdges != CertifiedEdgeOverrides->end() &&
               CandidateEdges->second == CandidateTargets;
      for (va_t Root : Roots) {
        const auto Position = Graph.InsnToBlock.find(Root);
        const auto Record = Insns.find(Root);
        if (Position == Graph.InsnToBlock.end() || Position->second < 0 ||
            size_t(Position->second) >= Graph.Blocks.size() ||
            Graph.Blocks[Position->second].Start != Root ||
            Record == Insns.end() || Record->second.Addr != Root ||
            Record->second.Size == 0 || Record->second.IsInstructionGuard)
          Closed = false;
      }
      // Check all retained instructions, including a malformed branch hidden
      // before a block's last instruction. Ordinary RET is an allowed exit.
      for (const ResolverInsnSnapshot &Record : Snapshot) {
        const auto Position = Graph.InsnToBlock.find(Record.Addr);
        if (Position == Graph.InsnToBlock.end() || !Record.IsBranch ||
            !Record.IsIndirect || Record.IsCall || Record.IsRet)
          continue;
        if (!CertifiedEdgeOverrides->count(Record.Addr) ||
            Position->second < 0 ||
            size_t(Position->second) >= Graph.Blocks.size() ||
            !Graph.Blocks[Position->second].LastInsn ||
            Graph.Blocks[Position->second].LastInsn->Addr != Record.Addr)
          Closed = false;
      }
    }
    for (const ResolverFlowBlock &Block : Graph.Blocks) {
      const ResolverInsnSnapshot *Last = Block.LastInsn;
      const bool NeedsModeledFallthrough =
          Last && !Last->IsRet && (!Last->IsBranch || Last->IsCall) &&
          (!Last->IsNoReturnCall || Last->IsCond);
      if (Block.ExternalSuccs != 0 || Block.HasCall ||
          Block.HasOpaqueTerminator || Block.HasResumableTerminator ||
          (Last && Last->IsIndirect && !Last->IsRet &&
           Last->JumpTableTargets.empty()) ||
          (Last && Last->IsBranch && !Last->IsIndirect && !Last->IsCall &&
           Last->BranchTarget == InvalidVA) ||
          (NeedsModeledFallthrough && Block.Succs.empty())) {
        Closed = false;
        break;
      }
    }
  }

  std::set<va_t> Reachable;
  const size_t ReachableLookupWork =
      orderedSetLookupWork(Graph.InsnToBlock.size());
  if (GraphWorkBudget &&
      (ReachableLookupWork > std::numeric_limits<size_t>::max() - 4 ||
       (!Graph.InsnToBlock.empty() &&
        ReachableLookupWork + 4 >
            std::numeric_limits<size_t>::max() / Graph.InsnToBlock.size()))) {
    *GraphWorkBudget = 0;
    return {};
  }
  if (!consumeResolverGraphWork(GraphWorkBudget,
                                GraphWorkBudget ? Graph.InsnToBlock.size() *
                                                      (ReachableLookupWork + 4)
                                                : 0))
    return {};
  for (const auto &[Addr, Block] : Graph.InsnToBlock) {
    (void)Block;
    Reachable.insert(Addr);
  }
  if (ClosedWorldControlFlow)
    *ClosedWorldControlFlow = Closed;
  if (AnalysisComplete)
    *AnalysisComplete = true;
  return Reachable;
}

std::vector<std::optional<bool>> CFGBuilder::tableLoadConditionValues(
    llvm::ArrayRef<va_t> BranchAddrs, const JumpTableInfo &Info,
    bool *AnalysisComplete, size_t *GraphWorkBudget,
    const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides) const {
  if (AnalysisComplete)
    *AnalysisComplete = false;
  RequestedCompleteJumpTableProof = true;

  size_t LegacyWorkBudget = limits::kMaxJumpTableEvidenceWork;
  size_t *EvidenceBudget =
      GraphWorkBudget ? GraphWorkBudget : &LegacyWorkBudget;
  bool Complete = true;
  auto consumeWork = [&](size_t Amount = 1) {
    if (!consumeResolverGraphWork(EvidenceBudget, Amount)) {
      Complete = false;
      return false;
    }
    return true;
  };
  auto consumeProduct = [&](size_t Count, size_t Cost) {
    if (Count != 0 && Cost > std::numeric_limits<size_t>::max() / Count) {
      *EvidenceBudget = 0;
      Complete = false;
      return false;
    }
    return consumeWork(Count * Cost);
  };
  const size_t MaxQueries = GraphWorkBudget
                                ? limits::kMaxJumpTableValueMatchEvidenceWork
                                : limits::kMaxJumpTableEntries;
  if (BranchAddrs.size() > MaxQueries ||
      !consumeProduct(BranchAddrs.size(), 3) || !consumeWork(2)) {
    if (GraphWorkBudget)
      *GraphWorkBudget = 0;
    return {};
  }
  std::vector<std::optional<bool>> Results(BranchAddrs.size());
  if (!JumpTableProofContextComplete || Info.TableLoadAddr == InvalidVA)
    return Results;
  if (BranchAddrs.empty()) {
    if (AnalysisComplete)
      *AnalysisComplete = true;
    return Results;
  }

  if (CertifiedEdgeOverrides && GraphWorkBudget) {
    const size_t Lookup = orderedSetLookupWork(CertifiedEdgeOverrides->size());
    if (!Insns.empty() &&
        Lookup > std::numeric_limits<size_t>::max() / Insns.size()) {
      *GraphWorkBudget = 0;
      return Results;
    }
    if (!consumeResolverGraphWork(GraphWorkBudget, Insns.size() * Lookup))
      return Results;
  }

  std::vector<ResolverInsnSnapshot> Snapshot;
  if (!copyResolverInsnSnapshots(
          Insns, Snapshot,
          [&](va_t Addr, const auto &Rec) -> const std::vector<va_t> & {
            if (CertifiedEdgeOverrides) {
              const auto Override = CertifiedEdgeOverrides->find(Addr);
              if (Override != CertifiedEdgeOverrides->end())
                return Override->second;
            }
            return Rec.JumpTableTargets;
          },
          consumeWork))
    return Results;

  std::map<va_t, const ResolverInsnSnapshot *> SnapshotByAddr;
  for (const ResolverInsnSnapshot &S : Snapshot) {
    if (!consumeWork() ||
        !consumeWork(orderedSetLookupWork(SnapshotByAddr.size())))
      return Results;
    auto Position = ascendingLowerBound(SnapshotByAddr, S.Addr);
    if (Position == SnapshotByAddr.end() || Position->first != S.Addr) {
      if (!consumeWork(5))
        return Results;
      SnapshotByAddr.emplace_hint(Position, S.Addr, &S);
    }
  }
  const std::set<va_t> &ProofRoots = ActiveJumpTableProofRoots
                                         ? *ActiveJumpTableProofRoots
                                         : PersistentCFGRoots;
  bool GraphComplete = false;
  const auto GraphLease = ResolverGraphCache::acquire(
      *this, Snapshot, ProofRoots, EvidenceBudget, GraphComplete);
  if (!GraphComplete) {
    Complete = false;
    return Results;
  }
  const ResolverFlowGraph &Graph = GraphLease.graph();
  const size_t ControlWorkBefore = *EvidenceBudget;
  if (GraphLease.Cached)
    if (const auto *Batch = GraphLease.Cached->findConditions(
            BranchAddrs, Info.TableLoadAddr, *EvidenceBudget)) {
      *EvidenceBudget -= Batch->Work;
      if (AnalysisComplete)
        *AnalysisComplete = true;
      return Batch->Results;
    }
  auto RememberComplete = [&] {
    if (Complete && GraphLease.Cached)
      GraphLease.Cached->rememberConditions(
          BranchAddrs, Info.TableLoadAddr, Results,
          ControlWorkBefore - *EvidenceBudget);
    if (AnalysisComplete)
      *AnalysisComplete = Complete;
  };
  if (!consumeWork(orderedSetLookupWork(Graph.InsnToBlock.size())))
    return Results;
  auto LI = Graph.InsnToBlock.find(Info.TableLoadAddr);
  if (LI == Graph.InsnToBlock.end()) {
    RememberComplete();
    return Results;
  }
  const int LoadBlock = LI->second;

  // Two dominator trees answer all guard-deletion reachability queries.
  // Forward dominance identifies guards every root-to-load path crosses.
  // In the reverse graph rooted at the load, a guard dominates a successor
  // exactly when every successor-to-load path crosses that guard again.
  // Rewalking the entire graph for every conditional branch was quadratic.
  struct Dominance {
    std::vector<size_t> Enter;
    std::vector<size_t> Exit;
    bool reaches(int Node) const { return Enter[Node] != 0; }
    bool dominates(int A, int B) const {
      return reaches(A) && reaches(B) && Enter[A] <= Enter[B] &&
             Exit[B] <= Exit[A];
    }
  };
  auto dominance = [&](bool Reverse,
                       llvm::ArrayRef<int> Roots) -> std::optional<Dominance> {
    const int VirtualRoot = static_cast<int>(Graph.Blocks.size());
    const size_t Count = Graph.Blocks.size() + 1;
    // Prepay the dense arrays, DFS buffers and their lifetimes. Traversal and
    // convergence work are charged below, including irreducible graphs.
    if (!consumeProduct(Count, 40))
      return std::nullopt;
    std::vector<bool> IsRoot(Count, false);
    for (int Root : Roots) {
      if (!consumeWork())
        return std::nullopt;
      IsRoot[Root] = true;
    }
    auto successors = [&](int Node) -> llvm::ArrayRef<int> {
      if (Node == VirtualRoot)
        return Roots;
      return Reverse ? Graph.Blocks[Node].Preds : Graph.Blocks[Node].Succs;
    };
    std::vector<int> RPONumber(Count, -1);
    std::vector<int> Order;
    std::vector<std::pair<int, size_t>> Stack;
    Order.reserve(Count);
    Stack.reserve(Count);
    Stack.emplace_back(VirtualRoot, 0);
    RPONumber[VirtualRoot] = -2;
    while (!Stack.empty()) {
      if (!consumeWork(4))
        return std::nullopt;
      auto &[Node, Next] = Stack.back();
      const auto Succs = successors(Node);
      if (Next == Succs.size()) {
        Order.push_back(Node);
        Stack.pop_back();
      } else {
        const int Succ = Succs[Next++];
        if (RPONumber[Succ] == -1) {
          RPONumber[Succ] = -2;
          Stack.emplace_back(Succ, 0);
        }
      }
    }
    if (!consumeProduct(Order.size(), 3))
      return std::nullopt;
    std::reverse(Order.begin(), Order.end());
    for (size_t I = 0; I < Order.size(); ++I)
      RPONumber[Order[I]] = static_cast<int>(I);
    std::vector<int> IDom(Count, -1);
    IDom[VirtualRoot] = VirtualRoot;
    bool Changed = true;
    while (Changed) {
      Changed = false;
      for (int Node : Order) {
        if (!consumeWork(4))
          return std::nullopt;
        if (Node == VirtualRoot)
          continue;
        int Parent = IsRoot[Node] ? VirtualRoot : -1;
        const auto &Preds =
            Reverse ? Graph.Blocks[Node].Succs : Graph.Blocks[Node].Preds;
        for (int Pred : Preds) {
          if (!consumeWork(3))
            return std::nullopt;
          if (IDom[Pred] == -1)
            continue;
          if (Parent == -1) {
            Parent = Pred;
            continue;
          }
          int Other = Pred;
          while (Parent != Other) {
            if (!consumeWork(4))
              return std::nullopt;
            if (RPONumber[Parent] > RPONumber[Other])
              Parent = IDom[Parent];
            else
              Other = IDom[Other];
          }
        }
        if (IDom[Node] != Parent) {
          IDom[Node] = Parent;
          Changed = true;
        }
      }
    }
    std::vector<int> FirstChild(Count, -1), NextSibling(Count, -1);
    for (int Node : Order) {
      if (!consumeWork(4))
        return std::nullopt;
      if (Node == VirtualRoot)
        continue;
      NextSibling[Node] = FirstChild[IDom[Node]];
      FirstChild[IDom[Node]] = Node;
    }
    Dominance Result{std::vector<size_t>(Count), std::vector<size_t>(Count)};
    size_t Clock = 0;
    Stack.emplace_back(VirtualRoot, 0);
    while (!Stack.empty()) {
      if (!consumeWork(4))
        return std::nullopt;
      const int Node = Stack.back().first;
      if (!Result.Enter[Node])
        Result.Enter[Node] = ++Clock;
      int &Child = FirstChild[Node];
      if (Child == -1) {
        Result.Exit[Node] = ++Clock;
        Stack.pop_back();
      } else {
        const int Next = Child;
        Child = NextSibling[Child];
        Stack.emplace_back(Next, 0);
      }
    }
    return Result;
  };
  const auto Forward = dominance(false, Graph.RootBlocks);
  if (!Forward)
    return Results;
  if (!Forward->reaches(LoadBlock)) {
    RememberComplete();
    return Results;
  }
  const std::array<int, 1> ReverseRoots = {LoadBlock};
  const auto Reverse = dominance(true, ReverseRoots);
  if (!Reverse)
    return Results;
  bool BlockLookupComplete = true;
  auto blockFor = [&](va_t Addr) -> int {
    if (!consumeWork(orderedSetLookupWork(Graph.InsnToBlock.size()))) {
      BlockLookupComplete = false;
      return -1;
    }
    auto It = Graph.InsnToBlock.find(Addr);
    return It == Graph.InsnToBlock.end() ? -1 : It->second;
  };

  for (size_t QueryIndex = 0; QueryIndex < BranchAddrs.size(); ++QueryIndex) {
    if (!consumeWork())
      return Results;
    const va_t BranchAddr = BranchAddrs[QueryIndex];
    if (!consumeWork(orderedSetLookupWork(SnapshotByAddr.size())) ||
        !consumeWork(orderedSetLookupWork(Graph.InsnToBlock.size())))
      return Results;
    auto SnapshotIt = SnapshotByAddr.find(BranchAddr);
    auto BI = Graph.InsnToBlock.find(BranchAddr);
    if (BranchAddr == InvalidVA || SnapshotIt == SnapshotByAddr.end() ||
        BI == Graph.InsnToBlock.end())
      continue;
    const ResolverInsnSnapshot *BranchSnapshot = SnapshotIt->second;
    if (!BranchSnapshot->IsBranch || !BranchSnapshot->IsCond)
      continue;
    const int GuardBlock = BI->second;
    if (GuardBlock == LoadBlock || !Forward->dominates(GuardBlock, LoadBlock))
      continue;

    const ResolverFlowBlock &Guard = Graph.Blocks[GuardBlock];
    if (Guard.ExternalSuccs >
        std::numeric_limits<size_t>::max() - Guard.Succs.size()) {
      Complete = false;
      return Results;
    }
    const size_t TotalSuccs = Guard.Succs.size() + Guard.ExternalSuccs;
    // A predicated terminal effect has one published CFG successor (the skip
    // edge); executing RETURN/INDIR_BR exits the local graph instead of
    // contributing a second successor node.  Validate that terminal shape
    // below before accepting it as the missing edge.
    if (TotalSuccs < 2 && !BranchSnapshot->IsInstructionGuard)
      continue;

    if (!consumeWork(BranchSnapshot->Ops.size()))
      return Results;
    const auto Edges = resolverConditionEdges(*BranchSnapshot);
    if (!Edges || Edges->TrueTarget == InvalidVA ||
        (BranchSnapshot->IsInstructionGuard && !Edges->GuardedTerminalEffect))
      continue;
    const va_t TrueTarget = Edges->TrueTarget;
    const va_t FalseTarget = Edges->FalseTarget;
    const bool GuardedTerminalEffect = Edges->GuardedTerminalEffect;
    const int TrueBlock = blockFor(TrueTarget);
    if (!BlockLookupComplete)
      return Results;
    const int FalseBlock = blockFor(FalseTarget);
    if (!BlockLookupComplete)
      return Results;
    const bool TrueReaches = TrueBlock >= 0 && Reverse->reaches(TrueBlock) &&
                             !Reverse->dominates(GuardBlock, TrueBlock);
    const bool FalseReaches = !GuardedTerminalEffect && FalseBlock >= 0 &&
                              Reverse->reaches(FalseBlock) &&
                              !Reverse->dominates(GuardBlock, FalseBlock);
    if (TrueReaches != FalseReaches)
      Results[QueryIndex] = TrueReaches;
  }
  RememberComplete();
  return Results;
}

std::optional<bool>
CFGBuilder::tableLoadConditionValue(va_t BranchAddr, const JumpTableInfo &Info,
                                    size_t *GraphWorkBudget) const {
  bool Complete = false;
  const std::vector<std::optional<bool>> Results =
      tableLoadConditionValues({BranchAddr}, Info, &Complete, GraphWorkBudget);
  return Complete && Results.size() == 1 ? Results.front() : std::nullopt;
}

bool CFGBuilder::branchControlsTableLoad(va_t BranchAddr,
                                         const JumpTableInfo &Info,
                                         size_t *GraphWorkBudget) const {
  return tableLoadConditionValue(BranchAddr, Info, GraphWorkBudget).has_value();
}

/// Resolve an address nd-var to a stack/frame slot key (base = SP/FP register
/// plus a constant byte offset).  Returns false for any non-SP/FP base or a
/// scaled-index address, so store-to-load forwarding never crosses heap/global
/// memory (which would be unsound).
bool frameSlotKey(const std::vector<LowOp> &Ops, int FromIdx, NdVar AddrV,
                  const TargetRegInfo &TRI, uint64_t &BaseReg, int64_t &Off) {
  Off = 0;
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    if (AddrV.isReg()) {
      if (!TRI.isFrameReg(AddrV.Offset))
        return false;
      BaseReg = AddrV.Offset;
      return true;
    }
    if (!AddrV.isTemp())
      return false;
    int D = reachingDefIdx(Ops, FromIdx, AddrV);
    if (D < 0)
      return false;
    const LowOp &A = Ops[D];
    if (A.Opcode == NdOp::COPY && A.NumInputs >= 1) {
      AddrV = A.Inputs[0];
      FromIdx = D - 1;
      continue;
    }
    if (A.Opcode == NdOp::INT_ADD && A.NumInputs >= 2) {
      int CW = A.Inputs[1].isConst() ? 1 : (A.Inputs[0].isConst() ? 0 : -1);
      if (CW < 0)
        return false;
      if (scaledIndexReg(Ops, D - 1, A.Inputs[1 - CW]) != InvalidVA)
        return false;
      const std::optional<int64_t> Delta =
          stackSignedDelta(A.Inputs[CW], A.Output.Size);
      if (!Delta)
        return false;
      const std::optional<int64_t> Next =
          stackCheckedOffset(Off, *Delta, false);
      if (!Next)
        return false;
      Off = *Next;
      AddrV = A.Inputs[1 - CW];
      FromIdx = D - 1;
      continue;
    }
    if (A.Opcode == NdOp::INT_SUB && A.NumInputs >= 2 &&
        A.Inputs[1].isConst()) {
      const std::optional<int64_t> Delta =
          stackSignedDelta(A.Inputs[1], A.Output.Size);
      if (!Delta)
        return false;
      const std::optional<int64_t> Next = stackCheckedOffset(Off, *Delta, true);
      if (!Next)
        return false;
      Off = *Next;
      AddrV = A.Inputs[0];
      FromIdx = D - 1;
      continue;
    }
    return false;
  }
  return false;
}

} // namespace neverd
