//===- SBFCallXEntryClosure.cpp - Loader-rooted CALLX reachability --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFCallXEntryClosure.h"

#include "neverd/sbf/analysis/SBFAnalysisLimits.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"
#include "neverd/sbf/runtime/SBFVMConfig.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"

#include <array>
#include <bitset>
#include <cassert>
#include <cstdint>
#include <deque>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::sbf {
namespace {

using BlockState = std::pair<size_t, size_t>; // Invocation and basic block.
using ArgumentKey = std::array<RegisterValue, kArgumentRegisterCount>;
constexpr size_t TreeLinks = 4 * sizeof(void *);

bool meetRegister(RegisterValue &Old, const RegisterValue &Incoming) {
  if (Old.ValueKind == RegisterValue::Kind::Unknown || Old == Incoming)
    return false;
  Old = {};
  return true;
}

// EntryFlow starts with absolute addresses, drops nonconstants after each
// transfer and intersects facts at joins. Store that scalar domain between
// visits; joins and transfers themselves still use MachineState.
// The byte model is independent: a partial overwrite may kill a typed cell
// while leaving some of its bytes available to subsequent loads.
struct BlockInput {
  struct Cell {
    uint64_t Address;
    uint64_t Value;
    unsigned Width;
    bool operator==(const Cell &) const = default;
  };

  explicit BlockInput(const MachineState &State) : Bytes(State.Scratch.Memory) {
    for (unsigned R = 0; R < kRegisterCount; ++R) {
      const auto &V = State[R];
      if (V.ValueKind == RegisterValue::Kind::Unknown)
        continue;
      assert(V.ValueKind == RegisterValue::Kind::Constant);
      Known.set(R);
      Values[R] = V.Value;
    }
    Cells.reserve(State.Scratch.Values.size());
    State.Scratch.Values.visitScalarCells([&](const RegisterValue &Key,
                                              unsigned Width,
                                              const ProvenValueSet &Set) {
      const auto V = Set.singleton();
      assert(Key.ValueKind == RegisterValue::Kind::Constant &&
             V.ValueKind == RegisterValue::Kind::Constant);
      Cells.push_back({Key.Value, V.Value, Width});
    });
  }

  MachineState expand() const {
    MachineState State;
    for (unsigned R = 0; R < kRegisterCount; ++R)
      if (Known[R])
        State.Registers[R] = {RegisterValue::Kind::Constant, Values[R]};
    State.Scratch.Memory = Bytes;
    for (const auto &C : Cells)
      State.Scratch.Values.writeValues(
          {RegisterValue::Kind::Constant, C.Address},
          RegisterValue{RegisterValue::Kind::Constant, C.Value}, C.Width);
    return State;
  }

  size_t retainedBytes() const {
    const size_t Runs =
        Bytes.empty() ? 0 : Bytes.retainedByteEstimate() - sizeof(Bytes);
    const size_t Storage =
        Cells.capacity() ? Cells.capacity() * sizeof(Cell) + 2 * sizeof(void *)
                         : 0;
    return sizeof(*this) + Runs + Storage;
  }

  bool operator==(const BlockInput &) const = default;

  std::bitset<kRegisterCount> Known;
  std::array<uint64_t, kRegisterCount> Values{};
  MemoryModel Bytes;
  std::vector<Cell> Cells;
};

struct ExitFacts {
  RegisterValue R0;
  ScratchState OlderFrames;
};

struct Variant {
  ArgumentKey Key;
  size_t ID;
};

struct Invocations {
  std::vector<Variant> Variants;
  std::optional<size_t> Overflow;
};

struct Invocation {
  size_t EntryBlock;
  std::set<BlockState> Callers;
  std::optional<ExitFacts> Returned;
};

class EntryFlow {
public:
  EntryFlow(const SBFProgram &P, bool Never)
      : Program(P), AssumeNeverReturningSyscalls(Never), Index(P.Med),
        Successors(P.Med.Blocks.size()), Predecessors(P.Med.Blocks.size()) {
    for (const auto &Edge : P.Low.Edges)
      if (Edge.To && getEdgeKindInfo(Edge.Kind).IsIntraprocedural) {
        Successors[Edge.From].push_back(*Edge.To);
        Predecessors[*Edge.To].push_back(Edge.From);
      }
  }

  llvm::Expected<CallXEntryClosure> run(std::vector<size_t> Inventory,
                                        size_t IndexBytes);

private:
  bool charge(size_t Bytes) {
    if (Bytes > kCallXContextRetainedByteBudget - Retained) {
      Limit = kCallXContextMemoryBudgetDiagnostic;
      return false;
    }
    Retained += Bytes;
    return true;
  }

  bool resizeCharge(size_t Before, size_t After) {
    if (After > Before)
      return charge(After - Before);
    Retained -= Before - After;
    return true;
  }

  bool visit() {
    if (Report.InstructionVisits == kCallXContextInstructionVisitBudget) {
      Limit = kCallXContextWorkBudgetDiagnostic;
      return false;
    }
    ++Report.InstructionVisits;
    return true;
  }

  std::optional<size_t> entryBlock(size_t Slot) const {
    const auto &Blocks = Program.Med.Blocks;
    auto It = llvm::lower_bound(Blocks, Slot, [](const MedBlock &B, size_t S) {
      return B.StartSlot < S;
    });
    if (It == Blocks.end() || It->StartSlot != Slot)
      return std::nullopt;
    return It->ID;
  }

  size_t invocation(size_t Entry, const RegisterState &Registers);
  void open(size_t Slot) {
    if (Report.OpenTransfers.insert(Slot).second)
      charge(sizeof(size_t) + TreeLinks);
  }
  void schedule(BlockState Where);
  void push(BlockState Where, const MachineState &State);
  bool meetScratch(ScratchState &Old, const ScratchState &Other);
  void returned(size_t Owner, const MachineState &State);
  void transfer(const MedInstruction &I, MachineState &State) const;
  std::optional<std::set<size_t>> literalTargets(size_t Entry, size_t Block,
                                                 size_t Use, unsigned Reg);
  bool call(const MedInstruction &I, BlockState Where, MachineState &State);
  void process(BlockState Where);
  const SBFProgram &Program;
  bool AssumeNeverReturningSyscalls;
  MedInstructionIndex Index;
  std::vector<std::vector<size_t>> Successors, Predecessors;
  std::map<size_t, Invocations> Entries;
  std::deque<Invocation> Owners;
  std::map<BlockState, BlockInput> Incoming;
  std::set<BlockState> Queued;
  std::deque<BlockState> Work;
  std::set<size_t> VisitedBlocks;
  std::map<size_t, std::set<size_t>> Edges;
  size_t Retained = 0;
  llvm::StringRef Limit;
  CallXEntryClosure Report;
};

size_t EntryFlow::invocation(size_t Entry, const RegisterState &Registers) {
  // Partitioning decides which states will meet. Omitted registers and
  // previously unseen scratch always flow into the ordinary block join.
  ArgumentKey Key;
  std::copy_n(Registers.begin() + kFirstArgumentRegister, Key.size(),
              Key.begin());
  auto [It, Inserted] = Entries.try_emplace(Entry);
  auto &Bank = It->second;
  if (Inserted)
    charge(sizeof(Invocations) + sizeof(size_t) + TreeLinks);
  for (const Variant &V : Bank.Variants)
    if (V.Key == Key)
      return V.ID;
  if (Bank.Overflow)
    return *Bank.Overflow;
  size_t ID = Owners.size();
  charge(sizeof(Invocation) + 2 * sizeof(void *));
  Owners.push_back({Entry, {}, std::nullopt});
  if (Bank.Variants.size() == kCallXContextSpecializationsPerEntry)
    Bank.Overflow = ID;
  else {
    charge(2 * sizeof(Variant));
    Bank.Variants.push_back({Key, ID});
  }
  return ID;
}

void EntryFlow::schedule(BlockState Where) {
  if (Queued.insert(Where).second)
    Work.push_back(Where);
}

bool EntryFlow::meetScratch(ScratchState &Old, const ScratchState &Other) {
  ScratchState Common = Old;
  Common.meet(Other);
  if (Common == Old)
    return false;
  if (!resizeCharge(Old.retainedByteEstimate(), Common.retainedByteEstimate()))
    return false;
  Old = std::move(Common);
  return true;
}

void EntryFlow::push(BlockState Where, const MachineState &State) {
  auto It = Incoming.find(Where);
  if (It == Incoming.end()) {
    // Charge the map node and both queue representations once per location.
    BlockInput Input(State);
    if (charge(Input.retainedBytes() + 3 * sizeof(BlockState) +
               2 * TreeLinks)) {
      Incoming.emplace(Where, std::move(Input));
      schedule(Where);
    }
    return;
  }
  auto &Previous = It->second;
  MachineState Common = Previous.expand();
  Common.Scratch.meet(State.Scratch);
  for (unsigned R = 0; R < kRegisterCount; ++R)
    meetRegister(Common.Registers[R], State.Registers[R]);
  BlockInput Joined(Common);
  if (Joined == Previous)
    return;
  if (!resizeCharge(Previous.retainedBytes(), Joined.retainedBytes()))
    return;
  Previous = std::move(Joined);
  schedule(Where);
}

void EntryFlow::returned(size_t Owner, const MachineState &State) {
  ExitFacts Result{State.Registers[kReturnRegister], {}};
  const auto &Frame = State.Registers[kFramePointerRegister];
  if (!versionHasFeature(Program.Low.TheVersion,
                         VersionFeature::ManualStackFrames) &&
      Frame.ValueKind == RegisterValue::Kind::Constant) {
    // The loader supplies an absolute frame pointer. Retain complete scalar
    // cells in older frames, including a callee's stores via an out-parameter.
    const uint64_t Stride =
        automaticFrameStride(Program.Low.TheVersion, Program.Config);
    if (Frame.Value >= kStackStart + Stride &&
        Frame.Value <= kStackStart + kMemoryRegionSize) {
      const uint64_t Top = Frame.Value - Stride;
      State.Scratch.Values.visitScalarCells([&](const RegisterValue &Key,
                                                unsigned Width,
                                                const ProvenValueSet &Value) {
        if (Key.ValueKind == RegisterValue::Kind::Constant &&
            Key.Value >= kStackStart && Key.Value <= Top &&
            Width <= Top - Key.Value &&
            Value.singleton().ValueKind == RegisterValue::Kind::Constant)
          Result.OlderFrames.Values.writeValues(Key, Value, Width);
      });
    }
  }
  auto &Inv = Owners[Owner];
  if (!Inv.Returned) {
    if (!charge(Result.OlderFrames.retainedByteEstimate()))
      return;
    Inv.Returned = std::move(Result);
  } else {
    bool Changed = meetRegister(Inv.Returned->R0, Result.R0);
    Changed |= meetScratch(Inv.Returned->OlderFrames, Result.OlderFrames);
    if (!Changed)
      return;
  }
  for (BlockState Caller : Inv.Callers)
    schedule(Caller);
}

void EntryFlow::transfer(const MedInstruction &I, MachineState &State) const {
  applyTransfer(I, State, Program.ExecutableImage,
                ScratchLoadPolicy::ProvenValues);
  for (auto &R : State.Registers)
    if (R.ValueKind != RegisterValue::Kind::Constant)
      R = {};
}

std::optional<std::set<size_t>> EntryFlow::literalTargets(size_t Entry,
                                                          size_t Block,
                                                          size_t Use,
                                                          unsigned Reg) {
  // Recover every reaching literal if a join widened the scalar register.
  // A path to the invocation boundary without a definition leaves it open.
  using UsePoint = std::tuple<size_t, size_t, unsigned>;
  std::vector<UsePoint> Pending{{Block, Use, Reg}};
  std::set<UsePoint> Seen;
  std::set<size_t> Targets;
  size_t Bytes = 0;
  const auto Release = llvm::scope_exit([&] { Retained -= Bytes; });
  const auto Account = [&](size_t Count) {
    if (!charge(Count))
      return false;
    Bytes += Count;
    return true;
  };
  while (!Pending.empty()) {
    auto Point = Pending.back();
    Pending.pop_back();
    if (!Seen.insert(Point).second)
      continue;
    if (!Account(sizeof(UsePoint) + TreeLinks))
      return std::nullopt;
    auto [ID, End, R] = Point;
    const MedBlock &B = Program.Med.Blocks[ID];
    bool Defined = false;
    for (size_t S = End; S > B.StartSlot;) {
      const auto *I = Index.find(--S);
      if (!I)
        continue;
      if (!visit() || (I->Call != CallKind::None &&
                       R < callClobberedRegisterCount(I->Call)))
        return std::nullopt;
      if (I->Dst != R || !I->Semantics.WritesDestination)
        continue;
      if (I->Op == Operation::Mov && I->Form == OperandForm::DstSrc &&
          I->Width == kDoubleWordBitWidth) {
        R = I->Src;
        continue;
      }
      RegisterState Literal{};
      applyRegisterTransfer(*I, Literal, Program.ExecutableImage);
      if (Literal[R].ValueKind != RegisterValue::Kind::Constant)
        return std::nullopt;
      auto Target =
          rawCallXTargetSlot(Literal[R].Value, Program.Low.TextAddress,
                             Program.Low.Instructions.size());
      if (!Target)
        return std::nullopt;
      if (Targets.insert(*Target).second &&
          !Account(sizeof(size_t) + TreeLinks))
        return std::nullopt;
      Defined = true;
      break;
    }
    if (Defined)
      continue;
    if (ID == Entry || Predecessors[ID].empty())
      return std::nullopt;
    if (!Account(2 * sizeof(UsePoint) * Predecessors[ID].size()))
      return std::nullopt;
    for (size_t Pred : Predecessors[ID])
      Pending.emplace_back(Pred, Program.Med.Blocks[Pred].EndSlot, R);
  }
  return Targets;
}

bool EntryFlow::call(const MedInstruction &I, BlockState Where,
                     MachineState &State) {
  if (I.Call == CallKind::Syscall) {
    if (AssumeNeverReturningSyscalls && I.Syscall &&
        I.Syscall->ReturnKind == SyscallReturnKind::Never)
      return false;
    transfer(I, State);
    return true;
  }
  const bool Indirect = I.Op == Operation::CallX;
  std::set<size_t> Children;
  if (Indirect) {
    const auto &V = State.Registers[I.CallRegister];
    if (V.ValueKind == RegisterValue::Kind::Constant) {
      if (auto T = rawCallXTargetSlot(V.Value, Program.Low.TextAddress,
                                      Program.Low.Instructions.size()))
        Children.insert(*T);
    } else {
      const size_t Entry = Owners[Where.first].EntryBlock;
      const auto Key = std::pair{Program.Med.Blocks[Entry].StartSlot, I.Slot};
      auto It = Report.EntryLiteralTargets.find(Key);
      if (It != Report.EntryLiteralTargets.end()) {
        Children = It->second;
      } else if (auto Targets = literalTargets(Entry, Where.second, I.Slot,
                                               I.CallRegister);
                 Targets && !Targets->empty()) {
        const size_t Bytes = sizeof(Key) + sizeof(Children) + TreeLinks +
                             Targets->size() * (sizeof(size_t) + TreeLinks);
        if (!charge(Bytes))
          return false;
        Children = *Targets;
        Report.EntryLiteralTargets.emplace(Key, std::move(*Targets));
      }
    }
  } else if (I.Call == CallKind::Internal && I.CallTarget) {
    Children.insert(*I.CallTarget);
  }
  if (Children.empty() || llvm::any_of(Children, [&](size_t T) {
        return !entryBlock(T) || !Index.find(T);
      })) {
    open(I.Slot);
    transfer(I, State);
    return true;
  }

  const bool RuntimeFirst =
      !Indirect &&
      I.Dispatch == CallDispatchPolicy::LegacyRuntimeThenFunction &&
      Program.isSyscallRegistered(static_cast<uint32_t>(I.Immediate));
  MachineState Input = RuntimeFirst ? MachineState{} : State;
  pushAbstractFrame(Input.Registers, Program);
  std::optional<ExitFacts> Merged;
  for (size_t Child : Children) {
    const size_t TargetBlock = *entryBlock(Child);
    size_t ChildID = invocation(TargetBlock, Input.Registers);
    if (!Limit.empty())
      return false;
    push({ChildID, TargetBlock}, Input);
    if (!Limit.empty())
      return false;
    if (Indirect && Edges[I.Slot].insert(Child).second)
      charge(2 * (sizeof(size_t) + TreeLinks));
    auto &Inv = Owners[ChildID];
    if (Inv.Callers.insert(Where).second)
      charge(sizeof(BlockState) + TreeLinks);
    if (Inv.Returned) {
      if (!Merged)
        Merged = Inv.Returned;
      else {
        meetRegister(Merged->R0, Inv.Returned->R0);
        Merged->OlderFrames.meet(Inv.Returned->OlderFrames);
      }
    }
  }
  transfer(I, State);
  if (RuntimeFirst)
    return true;
  if (!Merged)
    return false;
  State.Registers[kReturnRegister] = Merged->R0;
  State.Scratch = std::move(Merged->OlderFrames);
  return true;
}

void EntryFlow::process(BlockState Where) {
  auto [Owner, ID] = Where;
  const auto &Block = Program.Med.Blocks[ID];
  if (VisitedBlocks.insert(ID).second && !charge(sizeof(size_t) + TreeLinks))
    return;
  MachineState State = Incoming.at(Where).expand();
  for (size_t S = Block.StartSlot; S < Block.EndSlot; ++S) {
    if (Program.Low.Instructions[S].isInvalid()) {
      open(S);
      return;
    }
    const auto *I = Index.find(S);
    if (!I)
      continue;
    if (!visit())
      return;
    if (I->Op == Operation::Exit) {
      returned(Owner, State);
      return;
    }
    if (I->Call == CallKind::None)
      transfer(*I, State);
    else if (!call(*I, Where, State) || !Limit.empty())
      return;
  }
  const auto *Last = Index.find(Block.EndSlot - 1);
  const bool Branch =
      Last && Last->Semantics.Terminator == TerminatorKind::ConditionalJump &&
      Last->BranchTarget;
  const bool RegisterRHS =
      Branch && Last->Semantics.Source == OperandSourceKind::SourceRegister;
  RegisterValue Right;
  std::optional<bool> Taken;
  if (Branch) {
    Right = RegisterRHS
                ? State.Registers[Last->Src]
                : RegisterValue{RegisterValue::Kind::Constant,
                                normalizeImmediate(Last->Immediate,
                                                   Last->Semantics.Immediate)};
    const auto &Left = State.Registers[Last->Dst];
    if (Left.ValueKind == RegisterValue::Kind::Constant &&
        Right.ValueKind == RegisterValue::Kind::Constant)
      Taken = evaluateBranchCondition(Last->Op, Last->Width, Left.Value,
                                      Right.Value);
  }
  for (size_t Child : Successors[ID]) {
    const size_t Start = Program.Med.Blocks[Child].StartSlot;
    bool Destination = Branch && Start == *Last->BranchTarget;
    const bool Distinct =
        Branch && *Last->BranchTarget != Last->Slot + Last->SlotWidth;
    if (Distinct && Taken && Destination != *Taken)
      continue;
    auto Next = State;
    if (Distinct && Last->Width == kDoubleWordBitWidth &&
        (Last->Op == Operation::Eq || Last->Op == Operation::Ne) &&
        Destination == (Last->Op == Operation::Eq)) {
      if (Right.ValueKind == RegisterValue::Kind::Constant)
        Next.Registers[Last->Dst] = Right;
      else if (RegisterRHS)
        Next.Registers[Last->Src] = State.Registers[Last->Dst];
    }
    push({Owner, Child}, Next);
  }
}

llvm::Expected<CallXEntryClosure> EntryFlow::run(std::vector<size_t> Inventory,
                                                 size_t IndexBytes) {
  charge(IndexBytes);
  const auto Loader = entryBlock(Program.Low.EntrySlot);
  if (!Loader)
    return llvm::createStringError("SBF loader entry has no MedIR block");
  MachineState Initial;
  Initial.Registers = programEntryRegisterFacts(Program);
  for (auto &R : Initial.Registers)
    if (R.ValueKind != RegisterValue::Kind::Constant)
      R = {};
  Initial.Registers[kFramePointerRegister] = {
      RegisterValue::Kind::Constant,
      initialFramePointer(Program.Low.TheVersion, Program.Config)};
  push({invocation(*Loader, Initial.Registers), *Loader}, Initial);
  while (!Work.empty() && Limit.empty()) {
    BlockState Where = Work.front();
    Work.pop_front();
    Queued.erase(Where);
    process(Where);
  }
  if (!Limit.empty())
    return llvm::make_error<llvm::StringError>(Limit,
                                               llvm::inconvertibleErrorCode());
  for (const auto &E : Program.Low.Edges)
    if (VisitedBlocks.contains(E.From) && !E.To && E.Kind != EdgeKind::Return &&
        E.Kind != EdgeKind::Fault && E.Kind != EdgeKind::IndirectCall)
      open(Program.Med.Blocks[E.From].StartSlot);
  if (!Limit.empty())
    return llvm::make_error<llvm::StringError>(Limit,
                                               llvm::inconvertibleErrorCode());
  Report.BlockStates = Incoming.size();
  if (Report.OpenTransfers.empty())
    for (size_t Slot : Inventory) {
      auto It = Edges.find(Slot);
      if (It == Edges.end())
        Report.UnreachableSlots.push_back(Slot);
      else
        Report.TargetSlots.emplace(Slot, std::move(It->second));
    }
  return std::move(Report);
}

} // namespace

llvm::Expected<CallXEntryClosure>
proveCallXEntryClosure(const SBFProgram &P, bool AssumeNeverReturningSyscalls) {
  std::vector<size_t> Inventory;
  for (const auto &I : P.Med.Instructions)
    if (I.Op == Operation::CallX && I.Call == CallKind::Indirect)
      Inventory.push_back(I.Slot);
  if (P.Med.Blocks.empty())
    return llvm::createStringError(
        "SBF entry closure requires the decoded control-flow graph");
  const size_t IndexBytes =
      P.Low.Instructions.size() * sizeof(const MedInstruction *) +
      P.Med.Blocks.size() * 2 * sizeof(std::vector<size_t>) +
      P.Low.Edges.size() * 4 * sizeof(size_t) +
      Inventory.capacity() * sizeof(size_t);
  if (IndexBytes > kCallXContextRetainedByteBudget)
    return llvm::make_error<llvm::StringError>(
        kCallXContextMemoryBudgetDiagnostic, llvm::inconvertibleErrorCode());
  return EntryFlow(P, AssumeNeverReturningSyscalls)
      .run(std::move(Inventory), IndexBytes);
}

} // namespace neverd::sbf
