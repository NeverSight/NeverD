//===- RegistrationAnalysisContinuation.cpp - Decompile-view resumes -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Root the continuations a direct MSVC x86 C++ frame's catches return where
/// the native proofs are deferred, and record the stack each resumes on.
//===----------------------------------------------------------------------===//

#include "RegistrationABIPrivate.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/COFFStackProbe.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// A value's distance from one of two bases: the stack pointer a stretch of
/// code starts with, or the frame pointer.
struct Distance {
  bool FromFrame = false;
  int64_t Offset = 0;
  bool operator==(const Distance &) const = default;
};

using Location = std::pair<VnodeSpace, uint64_t>;
using Known = std::map<Location, Distance>;

Location locationOf(const NdVar &V) { return {V.Space, V.Offset}; }

int64_t signedValue(const NdVar &V) {
  return V.Size >= 8 ? static_cast<int64_t>(V.Offset)
                     : llvm::SignExtend64(V.Offset, V.Size * 8);
}

std::optional<Distance> read(const Known &Values, const NdVar &V) {
  const auto It = Values.find(locationOf(V));
  return It == Values.end() ? std::nullopt : std::optional(It->second);
}

/// What \p Op leaves in its output as a distance from a base, through what an
/// address computation goes through.
std::optional<Distance> distanceOf(const LowOp &Op, const Known &Values) {
  // An address goes to memory zero-extended to the lifter's address width.
  if (Op.Output.Size != sizeof(uint32_t) && Op.Output.Size != sizeof(uint64_t))
    return std::nullopt;
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
    return Op.NumInputs == 1 ? read(Values, Op.Inputs[0]) : std::nullopt;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB: {
    if (Op.NumInputs != 2 || !Op.Inputs[1].isConst())
      return std::nullopt;
    auto Base = read(Values, Op.Inputs[0]);
    if (!Base)
      return std::nullopt;
    const int64_t Step = signedValue(Op.Inputs[1]);
    Base->Offset += Op.Opcode == NdOp::INT_ADD ? Step : -Step;
    return Base;
  }
  default:
    return std::nullopt;
  }
}

void note(const LowOp &Op, Known &Values) {
  if (Op.Output.Size == 0 || (!Op.Output.isReg() && !Op.Output.isTemp()))
    return;
  if (const auto Value = distanceOf(Op, Values))
    Values[locationOf(Op.Output)] = *Value;
  else
    Values.erase(locationOf(Op.Output));
}

bool isCall(const LowOp &Op) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
}

/// Where a catch's continuation resumes: the stack pointer the runtime puts
/// back, from the parent's entry (Callback zero) or from the entry of the
/// catch whose code it resumes.
struct Resume {
  va_t Callback = 0;
  int32_t Offset = 0;
  bool operator==(const Resume &) const = default;
};

/// What a stretch of code from some roots does with the stack pointer: its
/// distance at each return and at each write of the saved stack pointer's
/// slot, from what each root starts with.
struct Stretch {
  bool Valid = true;
  std::set<int> Blocks;
  struct Event {
    int Block;
    size_t Op;
    std::optional<int64_t> Depth;
  };
  std::vector<Event> Returns;
  std::vector<Event> Saves;
};

} // namespace

void CFGBuilder::closeAnalysisCxxContinuations(const BinaryImage &Img,
                                               Decoder &Dec, LowFunc &Func) {
  if (!usesAnalysisRecovery() || !Func.AnalysisOnly ||
      !Func.RegistrationStates || !Func.ExceptionMetadata)
    return;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  if (EH.ParseStatus != ExceptionParseStatus::Complete ||
      EH.Encoding != ExceptionEncoding::X86CxxFuncInfo || !EH.Cxx ||
      !EH.Registration || !EH.Cxx->hasValidStateGraph() ||
      (EH.Personality != ExceptionPersonality::CxxFrameHandler3 &&
       EH.Personality != ExceptionPersonality::CxxFrameHandlerX86) ||
      Func.Entry != EH.CodeRange.Begin ||
      EH.Cxx->TryBlocks.size() > limits::kMaxRegistrationEHRecords)
    return;
  const RegistrationChainInfo &Chain = *EH.Registration;
  // MSVC's direct frame: the node at [ebp-0xC], the try level at [ebp-4] and
  // the saved stack pointer the runtime resumes on at [ebp-0x10].
  if (Chain.RealignedFrame || Chain.RegistrationOffset != -12 ||
      Chain.TryLevelOffset != -4 || Chain.cxxRuntimeFrameOffset() != 0)
    return;
  const int64_t SavedSlot = int64_t(*Chain.RegistrationOffset) - 4;
  const NdVar SP = NdVar::reg(x86reg::RSP, sizeof(uint32_t));
  const NdVar FP = NdVar::reg(x86reg::RBP, sizeof(uint32_t));
  const NdVar Result = NdVar::reg(x86reg::RAX, sizeof(uint32_t));
  size_t Work = 0;
  const auto Charge = [&](size_t Amount) {
    if (Amount > limits::kMaxRegistrationEHStateWork - Work)
      return false;
    Work += Amount;
    return true;
  };

  // What a call does to the stack pointer when it returns: an exact page
  // probe allocates, a callee pops what its returns pop, and an import what
  // its declaration says.
  const auto CallDelta = [&](const LowOp &Call) -> std::optional<int64_t> {
    if (Call.Opcode == NdOp::CALL)
      return analysisCallStackDelta(Call);
    if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
        !Call.Inputs[0].isConst() || Call.Inputs[0].Size != sizeof(uint32_t))
      return std::nullopt;
    const auto Pop = registration_abi::checkedRegistrationImportStackPop(
        Img, Call.Inputs[0].Offset);
    return Pop ? std::optional<int64_t>(*Pop) : std::nullopt;
  };

  // The stack pointer the prologue saves for the runtime, from the frame
  // pointer: the last write of the slot before its first call.  A /GS frame
  // reserves the slot with `push ecx` first.
  const auto ParentSave = [&]() -> std::optional<int32_t> {
    Known Values{{locationOf(SP), {false, 0}}};
    std::optional<int64_t> Frame;
    std::optional<int64_t> Saved;
    std::set<int> Walked;
    for (int Id = 0; Id >= 0 && size_t(Id) < Func.Blocks.size() &&
                     Walked.insert(Id).second;) {
      const LowBlock &Block = Func.Blocks[Id];
      if (!Charge(Block.Ops.size() + 1))
        return std::nullopt;
      for (const LowOp &Op : Block.Ops) {
        if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
            Op.Inputs[0].isConst()) {
          const auto Probe =
              coff_loader::getCheckedX86AllocatingStackProbeCall(Img, Op.Addr);
          const auto Stack = read(Values, SP);
          if (!Probe || Probe->Helper.Begin != Op.Inputs[0].Offset || !Stack)
            return Frame && Saved ? std::optional(int32_t(*Saved - *Frame))
                                  : std::nullopt;
          Values.clear();
          Values[locationOf(SP)] = {false,
                                    Stack->Offset - Probe->AllocationBytes};
          if (Frame)
            Values[locationOf(FP)] = {false, *Frame};
          continue;
        }
        if (isCall(Op))
          return Frame && Saved ? std::optional(int32_t(*Saved - *Frame))
                                : std::nullopt;
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
          const auto Address = read(Values, Op.Inputs[0]);
          if (Frame && Address && Address->Offset == *Frame + SavedSlot) {
            const auto Value = read(Values, Op.Inputs[1]);
            Saved = Value ? std::optional(Value->Offset) : std::nullopt;
          }
          continue;
        }
        if (Op.Output == FP) {
          if (Frame)
            return std::nullopt;
          const auto Value = distanceOf(Op, Values);
          if (!Value || *Value != Distance{false, -4})
            return std::nullopt;
          Frame = Value->Offset;
        }
        note(Op, Values);
      }
      Id = Block.Succs.size() == 1 ? Block.Succs.front() : -1;
    }
    return Frame && Saved ? std::optional(int32_t(*Saved - *Frame))
                          : std::nullopt;
  };

  // Whether the parent's code writes the slot through EBP once: the
  // prologue's save, which no later write replaces.
  const auto SavesOnce = [&](const std::set<int> &Parent) {
    size_t Writes = 0;
    for (int Id : Parent) {
      const LowBlock &Block = Func.Blocks[Id];
      if (!Charge(Block.Ops.size() + 1))
        return false;
      // Distances from the frame pointer, within each instruction.
      Known Values;
      va_t Instruction = InvalidVA;
      for (const LowOp &Op : Block.Ops) {
        if (Op.Addr != Instruction) {
          Instruction = Op.Addr;
          Values = {{locationOf(FP), {true, 0}}};
        }
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
          const auto Address = read(Values, Op.Inputs[0]);
          Writes += Address && *Address == Distance{true, SavedSlot};
          continue;
        }
        note(Op, Values);
      }
    }
    return Writes == 1;
  };

  // Whether \p Output writes any part of EAX.
  const auto WritesResult = [&](const NdVar &Output) {
    return Output.isReg() && Output.Size &&
           Output.Offset < Result.Offset + Result.Size &&
           Result.Offset < Output.Offset + Output.Size;
  };

  // The code ordinary flow runs from \p Roots.
  const auto Reach = [&](const std::vector<int> &Roots) {
    std::set<int> Reached;
    std::vector<int> Pending = Roots;
    while (!Pending.empty()) {
      const int Id = Pending.back();
      Pending.pop_back();
      if (Id < 0 || size_t(Id) >= Func.Blocks.size() ||
          !Reached.insert(Id).second || !Charge(1))
        continue;
      for (int Succ : Func.Blocks[Id].Succs)
        Pending.push_back(Succ);
    }
    return Reached;
  };

  // The stack pointer through the code a catch runs from \p Roots, each with
  // its distance from the catch's entry.  It keeps EBP, the parent's frame,
  // and leaves only by its returns and calls that do not return, apart from
  // the parent's code.
  const auto Walk = [&](const std::vector<std::pair<int, int64_t>> &Roots,
                        const std::set<int> &Parent) {
    Stretch Result;
    std::map<int, int64_t> Depths;
    std::vector<int> Pending;
    for (const auto &[Id, Depth] : Roots) {
      if (const auto [It, New] = Depths.emplace(Id, Depth);
          !New && It->second != Depth)
        Result.Valid = false;
      Pending.push_back(Id);
    }
    while (Result.Valid && !Pending.empty()) {
      const int Id = Pending.back();
      Pending.pop_back();
      if (Id < 0 || size_t(Id) >= Func.Blocks.size() || Parent.count(Id)) {
        Result.Valid = false;
        break;
      }
      if (!Result.Blocks.insert(Id).second)
        continue;
      const LowBlock &Block = Func.Blocks[Id];
      if (!Charge(Block.Ops.size() + 1)) {
        Result.Valid = false;
        break;
      }
      Known Values{{locationOf(SP), {false, Depths.at(Id)}},
                   {locationOf(FP), {true, 0}}};
      bool Ended = false;
      for (size_t I = 0; I < Block.Ops.size() && !Ended; ++I) {
        const LowOp &Op = Block.Ops[I];
        const auto Stack = [&]() -> std::optional<int64_t> {
          const auto Value = read(Values, SP);
          return Value && !Value->FromFrame ? std::optional(Value->Offset)
                                            : std::nullopt;
        };
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
          const auto Address = read(Values, Op.Inputs[0]);
          if (Address && *Address == Distance{true, SavedSlot}) {
            const auto Value = read(Values, Op.Inputs[1]);
            Result.Saves.push_back({Id, I,
                                    Value && !Value->FromFrame
                                        ? std::optional(Value->Offset)
                                        : std::nullopt});
          }
          continue;
        }
        if (Op.Opcode == NdOp::RETURN) {
          Result.Returns.push_back({Id, I, Stack()});
          Ended = true;
          break;
        }
        if (isCall(Op)) {
          // A call that does not return ends the code it ends.
          if (Block.Succs.empty() &&
              std::none_of(Block.Ops.begin() + I + 1, Block.Ops.end(),
                           [](const LowOp &After) {
                             return isCall(After) ||
                                    After.Opcode == NdOp::RETURN;
                           })) {
            Ended = true;
            break;
          }
          const auto Delta = CallDelta(Op);
          const auto Before = Stack();
          if (!Delta || !Before) {
            Result.Valid = false;
            break;
          }
          Values.clear();
          Values[locationOf(SP)] = {false, *Before + *Delta};
          Values[locationOf(FP)] = {true, 0};
          continue;
        }
        if (Op.Output.isReg() && Op.Output.Offset == FP.Offset) {
          Result.Valid = false;
          break;
        }
        note(Op, Values);
      }
      if (!Result.Valid)
        break;
      if (Ended)
        continue;
      const auto Value = read(Values, SP);
      if (Block.Succs.empty() || !Value || Value->FromFrame) {
        Result.Valid = false;
        break;
      }
      for (int Succ : Block.Succs) {
        if (const auto [It, New] = Depths.emplace(Succ, Value->Offset);
            !New && It->second != Value->Offset) {
          Result.Valid = false;
          break;
        }
        Pending.push_back(Succ);
      }
    }
    return Result;
  };

  // Each catch's handler, by its try and its place in that try.
  struct Catch {
    uint32_t Try;
    uint32_t Index;
    va_t Handler;
  };
  std::vector<Catch> Catches;
  std::set<va_t> Handlers;
  for (size_t T = 0; T < EH.Cxx->TryBlocks.size(); ++T)
    for (size_t C = 0; C < EH.Cxx->TryBlocks[T].Handlers.size(); ++C) {
      const va_t Handler = EH.Cxx->TryBlocks[T].Handlers[C].HandlerVA;
      if (Catches.size() == limits::kMaxRegistrationEHRecords)
        return;
      Catches.push_back({uint32_t(T), uint32_t(C), Handler});
      Handlers.insert(Handler);
    }

  // The levels a try's own code sets: its range but for the catches of the
  // tries inside it, whose code runs on their own stacks.  An exception that
  // leaves a catch for an outer one restores the slot it found before the
  // outer catch runs, so only these say where the try's code is.
  const auto OwnLevels = [&](size_t T) {
    const CxxTryBlock &Try = EH.Cxx->TryBlocks[T];
    std::set<int32_t> Levels;
    for (int32_t Level = Try.TryLow; Level <= Try.TryHigh; ++Level)
      if (llvm::none_of(EH.Cxx->TryBlocks, [&](const CxxTryBlock &Inner) {
            return &Inner != &Try && Inner.TryLow >= Try.TryLow &&
                   Inner.CatchHigh <= Try.TryHigh && Level > Inner.TryHigh &&
                   Level <= Inner.CatchHigh;
          }))
        Levels.insert(Level);
    return Levels;
  };

  // One reading of the graph as it stands: every catch return it proves.
  // Nothing on a conflict between two readings of the same return.
  const auto ReadReturns = [&](const std::map<va_t, Resume> &Resumes)
      -> std::optional<std::vector<RegistrationCxxContinuation>> {
    std::map<va_t, int> ByStart;
    for (const LowBlock &Block : Func.Blocks) {
      if (Block.Id < 0 || size_t(Block.Id) >= Func.Blocks.size() ||
          &Func.Blocks[Block.Id] != &Block)
        return std::nullopt;
      ByStart.emplace(Block.StartAddr, Block.Id);
    }
    const auto BlockAt = [&](va_t Address) {
      const auto It = ByStart.find(Address);
      return It == ByStart.end() ? -1 : It->second;
    };
    const auto BlockHolding = [&](va_t Address) {
      auto It = ByStart.upper_bound(Address);
      if (It == ByStart.begin())
        return -1;
      --It;
      const LowBlock &Block = Func.Blocks[It->second];
      return Address < Block.EndAddr ? It->second : -1;
    };
    // The parent's code: its entry and the continuations that resume on its
    // stack.
    std::vector<int> ParentRoots{BlockAt(Func.Entry)};
    std::map<va_t, std::vector<std::pair<int, int64_t>>> Nested;
    for (const auto &[Target, Where] : Resumes) {
      const int Id = BlockAt(Target);
      if (Id < 0)
        return std::nullopt;
      if (Where.Callback)
        Nested[Where.Callback].emplace_back(Id, Where.Offset);
      else
        ParentRoots.push_back(Id);
    }
    const std::set<int> Parent = Reach(ParentRoots);
    std::map<va_t, std::set<int>> CatchCode;
    for (va_t Handler : Handlers) {
      const int Id = BlockAt(Handler);
      if (Id < 0 || !Func.Blocks[Id].Preds.empty() || Parent.count(Id))
        continue;
      std::vector<int> Roots{Id};
      for (const auto &[Root, Depth] : Nested[Handler])
        Roots.push_back(Root);
      CatchCode[Handler] = Reach(Roots);
    }
    // The stack pointer the slot holds while each try's own code runs.
    auto Saved = ParentSave();
    if (Saved && !SavesOnce(Parent))
      Saved.reset();
    std::map<size_t, Resume> TryResumes;
    for (size_t T = 0; T < EH.Cxx->TryBlocks.size(); ++T) {
      const std::set<int32_t> Levels = OwnLevels(T);
      std::optional<va_t> Owner;
      bool Agree = true;
      for (const RegistrationTryLevelStore &Store : Chain.TryLevelStores) {
        if (!Levels.count(Store.Level))
          continue;
        const int Id = BlockHolding(Store.StoreVA);
        if (Id < 0)
          continue;
        std::optional<va_t> Here;
        if (Parent.count(Id))
          Here = 0;
        for (const auto &[Handler, Code] : CatchCode)
          if (Code.count(Id)) {
            Agree &= !Here;
            Here = Handler;
          }
        Agree &= Here && (!Owner || *Owner == *Here);
        if (Here)
          Owner = Here;
      }
      if (!Agree || !Owner)
        continue;
      if (!*Owner) {
        if (Saved)
          TryResumes[T] = {0, *Saved};
        continue;
      }
      // A try inside a catch: the catch saves its own stack pointer where it
      // starts, before its first call.  The catch must be one try's alone,
      // the entry its stack pointer is named by.
      if (llvm::count_if(Catches, [&](const Catch &Other) {
            return Other.Handler == *Owner;
          }) != 1)
        continue;
      const Stretch Code = Walk({{BlockAt(*Owner), 0}}, Parent);
      if (!Code.Valid || Code.Saves.size() != 1 ||
          Code.Saves.front().Block != BlockAt(*Owner) ||
          !Code.Saves.front().Depth ||
          llvm::any_of(
              llvm::make_range(Func.Blocks[BlockAt(*Owner)].Ops.begin(),
                               Func.Blocks[BlockAt(*Owner)].Ops.begin() +
                                   Code.Saves.front().Op),
              isCall) ||
          *Code.Saves.front().Depth > 0 ||
          *Code.Saves.front().Depth <
              -int64_t(limits::kMaxSourceCallBorrowedBytes))
        continue;
      TryResumes[T] = {*Owner, int32_t(*Code.Saves.front().Depth)};
    }

    std::map<std::pair<va_t, int>, RegistrationCxxContinuation> Found;
    std::set<std::pair<va_t, int>> Conflicts;
    for (const Catch &Handler : Catches) {
      const auto Where = TryResumes.find(Handler.Try);
      const int Id = BlockAt(Handler.Handler);
      if (Where == TryResumes.end() || !CatchCode.count(Handler.Handler))
        continue;
      std::vector<std::pair<int, int64_t>> Roots{{Id, 0}};
      for (const auto &Root : Nested[Handler.Handler])
        Roots.push_back(Root);
      const Stretch Code = Walk(Roots, Parent);
      if (!Code.Valid || Code.Returns.empty())
        continue;
      std::vector<RegistrationCxxContinuation> Own;
      for (const Stretch::Event &Return : Code.Returns) {
        const LowBlock &Block = Func.Blocks[Return.Block];
        const LowOp &Op = Block.Ops[Return.Op];
        const uint8_t *Byte = Img.readVA(Op.Addr, 1);
        // `ret` at the depth the runtime called the catch at, with EAX the
        // constant the block loads last.
        std::optional<va_t> Target;
        for (size_t I = Return.Op; I-- > 0;)
          if (WritesResult(Block.Ops[I].Output)) {
            const LowOp &Load = Block.Ops[I];
            if (Load.Output == Result && Load.Opcode == NdOp::COPY &&
                Load.NumInputs == 1 && Load.Inputs[0].isConst() &&
                Load.Inputs[0].Size == sizeof(uint32_t))
              Target = Load.Inputs[0].Offset;
            break;
          }
        if (Return.Depth != 0 || !Byte || *Byte != 0xc3 || Op.NumInputs != 1 ||
            Op.Inputs[0] != Result || !Target || !EH.ownsCode(*Target) ||
            *Target == Func.Entry || Handlers.count(*Target) ||
            !isOwnedInteriorTarget(Img, *Target)) {
          Own.clear();
          break;
        }
        Own.push_back({Handler.Try, Handler.Index, Op.Addr, Block.EndAddr,
                       Op.Seq, *Target, Where->second.Offset,
                       Where->second.Callback});
      }
      for (RegistrationCxxContinuation &Resume : Own) {
        const auto Identity = std::make_pair(Resume.Address, Resume.OpSeq);
        const auto [It, New] = Found.emplace(Identity, Resume);
        if (!New && std::tie(It->second.TargetVA, It->second.SavedStackOffset,
                             It->second.SavedCallbackVA) !=
                        std::tie(Resume.TargetVA, Resume.SavedStackOffset,
                                 Resume.SavedCallbackVA))
          Conflicts.insert(Identity);
      }
    }
    std::vector<RegistrationCxxContinuation> Result;
    for (const auto &[Identity, Resume] : Found)
      if (!Conflicts.count(Identity))
        Result.push_back(Resume);
    return Result;
  };

  std::map<va_t, Resume> Resumes;
  std::set<va_t> Added;
  std::set<va_t> AddedPersistent;
  const auto Withdraw = [&]() {
    if (Added.empty())
      return;
    for (va_t Target : Added)
      DurableCFGRoots.erase(Target);
    for (va_t Target : AddedPersistent)
      PersistentCFGRoots.erase(Target);
    splitBlocks();
    rebuildBlocks(Func);
    multiStageResolve(Img, Dec, Func);
    convertIndirectTailCalls(Func);
  };
  for (size_t Round = 0;; ++Round) {
    const auto Read = ReadReturns(Resumes);
    if (!Read || Round > limits::kMaxRegistrationEHRecords) {
      Withdraw();
      return;
    }
    bool Grew = false;
    bool Conflict = false;
    for (const RegistrationCxxContinuation &Return : *Read) {
      const Resume Where{Return.SavedCallbackVA, Return.SavedStackOffset};
      const auto [It, New] = Resumes.emplace(Return.TargetVA, Where);
      if (!New) {
        Conflict |= It->second != Where;
        continue;
      }
      if (Added.size() == limits::kMaxRegistrationEHRecords) {
        Conflict = true;
        break;
      }
      // The runtime resumes here with the frame and the stack it saved; this
      // is no ordinary entry with unknown incoming registers.
      BlockStarts.insert(Return.TargetVA);
      if (DurableCFGRoots.insert(Return.TargetVA).second)
        Added.insert(Return.TargetVA);
      if (PersistentCFGRoots.insert(Return.TargetVA).second)
        AddedPersistent.insert(Return.TargetVA);
      if (!ExploredAddrs.count(Return.TargetVA))
        explore(Img, Dec, Return.TargetVA);
      Grew = true;
    }
    if (Conflict) {
      Withdraw();
      return;
    }
    if (!Grew) {
      // A continuation each catch return names is a root of the graph read.
      if (llvm::any_of(Resumes, [&](const auto &Entry) {
            return llvm::none_of(*Read, [&](const auto &Return) {
              return Return.TargetVA == Entry.first;
            });
          })) {
        Withdraw();
        return;
      }
      Func.RegistrationStates->AnalysisCxxContinuations = *Read;
      return;
    }
    splitBlocks();
    rebuildBlocks(Func);
    multiStageResolve(Img, Dec, Func);
    convertIndirectTailCalls(Func);
  }
}

} // namespace neverd
