//===- GoCurrentGoroutine.cpp - The goroutine Go code runs on ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read the goroutine and closure context registers of Go's internal ABI as
/// the values they hold.
///
//===----------------------------------------------------------------------===//

#include "GoCurrentGoroutine.h"

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/STLExtras.h"

#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {
/// The goroutine and the closure context are pointers.
constexpr uint16_t GoroutineBytes = 8;

MedOp goroutineRead(Intrinsic Id, const MedVar &Output, va_t Addr) {
  MedOp Read;
  Read.Opcode = NdOp::INTRINSIC;
  Read.Addr = Addr;
  Read.Output = Output;
  Read.addInput(MedVar::makeConst(static_cast<uint64_t>(Id), 2));
  return Read;
}

/// Give the reads of \p Register in \p Func the value \p Id reads: the
/// incoming value, and where \p AfterCalls, each call's clobber of it.
void defineGoRegisterValue(MedFunc &Func, uint64_t Register, Intrinsic Id,
                           bool AfterCalls) {
  if (Func.Blocks.empty())
    return;
  const auto Goroutine = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == Register &&
           V.Size == GoroutineBytes && V.Id >= 0;
  };
  using Key = std::pair<int, int>;
  const auto KeyOf = [](const MedVar &V) { return Key{V.Id, V.SSAVer}; };
  // The entry's leading copies name the registers the function takes
  // (findLiveInParamRegs), so a read at the entry follows them all.  One of
  // them may copy the incoming value.
  MedBlock &Entry = Func.Blocks.front();
  size_t Copies = 0;
  while (Copies < Entry.Ops.size() && Entry.Ops[Copies].Opcode == NdOp::COPY)
    ++Copies;
  std::optional<size_t> CopyAt;
  for (size_t I = 0; I < Copies && !CopyAt; ++I) {
    const MedOp &Op = Entry.Ops[I];
    if (Goroutine(Op.Output) && Op.NumInputs == 1 &&
        Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Id == Op.Output.Id &&
        Op.Inputs[0].SSAVer == 0)
      CopyAt = I;
  }
  // The versions of the register something reads but that copy.  A read
  // only dead code makes, or only a PHI no operation reads, becomes a read
  // dead code elimination drops later (intrinsicReadIsDiscardable): which
  // values a return or a call reads, arm64 binds only after this.
  std::set<Key> Read;
  std::optional<MedVar> Any;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args)
        if (Goroutine(Arg)) {
          Read.insert(KeyOf(Arg));
          Any = Arg;
        }
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      if (&Block == &Entry && CopyAt && I == *CopyAt)
        continue;
      const MedOp &Op = Block.Ops[I];
      for (unsigned In = 0; In < Op.NumInputs; ++In)
        if (Goroutine(Op.Inputs[In])) {
          Read.insert(KeyOf(Op.Inputs[In]));
          Any = Op.Inputs[In];
        }
    }
  }
  if (!Any)
    return;
  const int RegisterId = Any->Id;
  // The incoming value is the version nothing in the function defines:
  // version 0, unless an operation, a PHI or a call's clobber defines it, as
  // the first call's clobber does where the function reads the register only
  // after that call.
  const auto DefinesVersionZero = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Id == RegisterId && V.SSAVer == 0;
  };
  bool VersionZeroDefined =
      llvm::any_of(Func.CallClobbers, [&](const MedCallClobber &Clobber) {
        return DefinesVersionZero(Clobber.Value);
      });
  for (const MedBlock &Block : Func.Blocks) {
    if (VersionZeroDefined)
      break;
    VersionZeroDefined = llvm::any_of(Block.Phis,
                                      [&](const PhiNode &Phi) {
                                        return DefinesVersionZero(Phi.Output);
                                      }) ||
                         llvm::any_of(Block.Ops, [&](const MedOp &Op) {
                           return DefinesVersionZero(Op.Output);
                         });
  }
  // The incoming value: the read takes the copy's place, or defines it where
  // no copy names it, and every other read of it reads the read's result,
  // which the read at the entry dominates.
  const bool CopyRead = CopyAt && Read.count(KeyOf(Entry.Ops[*CopyAt].Output));
  const bool IncomingRead =
      !VersionZeroDefined && Read.count({RegisterId, 0}) != 0;
  if (CopyRead || IncomingRead) {
    MedVar Defined = *Any;
    Defined.SSAVer = 0;
    if (CopyAt) {
      Defined = Entry.Ops[*CopyAt].Output;
      Entry.Ops.erase(Entry.Ops.begin() + *CopyAt);
      --Copies;
    }
    // Another of the entry's copies that reads the incoming value follows
    // the read, which defines it: a copy has no effect to keep in place.
    std::vector<MedOp> Readers;
    for (size_t I = 0; I < Copies;) {
      const MedOp &Op = Entry.Ops[I];
      if (Op.NumInputs == 1 && Goroutine(Op.Inputs[0]) &&
          Op.Inputs[0].SSAVer == 0) {
        Readers.push_back(Op);
        Entry.Ops.erase(Entry.Ops.begin() + I);
        --Copies;
      } else {
        ++I;
      }
    }
    Entry.Ops.insert(Entry.Ops.begin() + Copies,
                     goroutineRead(Id, Defined, Entry.StartAddr));
    Entry.Ops.insert(Entry.Ops.begin() + Copies + 1, Readers.begin(),
                     Readers.end());
    if (Defined.SSAVer != 0) {
      const auto Rename = [&](MedVar &V) {
        if (Goroutine(V) && V.SSAVer == 0)
          V.SSAVer = Defined.SSAVer;
      };
      for (MedBlock &Block : Func.Blocks) {
        for (PhiNode &Phi : Block.Phis)
          for (auto &[Pred, Arg] : Phi.Args)
            Rename(Arg);
        for (MedOp &Op : Block.Ops)
          for (unsigned In = 0; In < Op.NumInputs; ++In)
            Rename(Op.Inputs[In]);
      }
    }
  }
  // Each call's clobber of the register that something reads: a read just
  // after the call defines it.
  if (!AfterCalls)
    return;
  std::map<uint32_t, MedVar> Clobbered;
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (Goroutine(Clobber.Value) && Clobber.PreservedPrefixSize == 0 &&
        Read.count(KeyOf(Clobber.Value)))
      Clobbered.emplace(Clobber.CallSiteId, Clobber.Value);
  if (Clobbered.empty())
    return;
  std::set<uint32_t> Placed;
  for (MedBlock &Block : Func.Blocks) {
    const auto Clobbers = [&](const MedOp &Op) {
      return (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
             Clobbered.count(Op.CallSiteId) && !Placed.count(Op.CallSiteId);
    };
    if (llvm::none_of(Block.Ops, Clobbers))
      continue;
    std::vector<MedOp> Ops;
    Ops.reserve(Block.Ops.size() + Clobbered.size());
    for (MedOp &Op : Block.Ops) {
      const bool Reads = Clobbers(Op);
      const uint32_t Site = Op.CallSiteId;
      const va_t Addr = Op.Addr;
      Ops.push_back(std::move(Op));
      if (Reads && Placed.insert(Site).second)
        Ops.push_back(goroutineRead(Id, Clobbered.at(Site), Addr));
    }
    Block.Ops = std::move(Ops);
  }
  std::vector<MedCallClobber> Kept;
  for (MedCallClobber &Clobber : Func.CallClobbers) {
    const auto It = Clobbered.find(Clobber.CallSiteId);
    if (!(Goroutine(Clobber.Value) && It != Clobbered.end() &&
          Placed.count(Clobber.CallSiteId) &&
          KeyOf(It->second) == KeyOf(Clobber.Value)))
      Kept.push_back(std::move(Clobber));
  }
  Func.CallClobbers = std::move(Kept);
}
} // namespace

bool addressesThroughEntryRegister(const MedFunc &Func, uint64_t Register) {
  if (Func.Blocks.empty())
    return false;
  using Key = std::pair<int, int>;
  const auto KeyOf = [](const MedVar &V) { return Key{V.Id, V.SSAVer}; };
  const auto Incoming = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == Register &&
           V.Size == GoroutineBytes && V.Id >= 0 && V.SSAVer == 0;
  };
  // The incoming value is the version nothing but an entry self-copy
  // defines, and the values a copy or a constant offset makes of it.
  std::set<Key> Derived;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      if (Incoming(Phi.Output))
        return false;
    for (const MedOp &Op : Block.Ops)
      if (Incoming(Op.Output) &&
          !(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Op.Inputs[0].Kind == MedVar::Reg &&
            Op.Inputs[0].Id == Op.Output.Id && Op.Inputs[0].SSAVer == 0))
        return false;
  }
  if (llvm::any_of(Func.CallClobbers, [&](const MedCallClobber &Clobber) {
        return Incoming(Clobber.Value);
      }))
    return false;
  const auto Through = [&](const MedVar &V) {
    return !V.isConst() && V.Id >= 0 &&
           (Incoming(V) || Derived.count(KeyOf(V)));
  };
  // Operations are in no dominance order here; a few rounds reach every
  // offset of an offset.
  for (unsigned Round = 0, Grew = 1; Grew && Round < 4; ++Round) {
    Grew = 0;
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops) {
        if (Op.Output.Id < 0 || Derived.count(KeyOf(Op.Output)) ||
            Incoming(Op.Output))
          continue;
        const bool Copy = Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                          Through(Op.Inputs[0]);
        const bool Offset =
            (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
            Op.NumInputs == 2 && Through(Op.Inputs[0]) &&
            Op.Inputs[1].isConst();
        if (Copy || Offset) {
          Derived.insert(KeyOf(Op.Output));
          Grew = 1;
        }
      }
  }
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
          Op.NumInputs >= 1 && Through(Op.Inputs[0]))
        return true;
  return false;
}

void defineGoCurrentGoroutine(MedFunc &Func, uint64_t Register) {
  defineGoRegisterValue(Func, Register, Intrinsic::GoCurrentGoroutine,
                        /*AfterCalls=*/true);
}

/// Whether the constant \p Offset adds the same to a value of \p Bytes
/// however it widens: as wide as the value, or narrower with its sign bit
/// clear, as the immediate arm64's `add x26, sp, #0x30` gives.
static bool exactOffset(const MedVar &Offset, uint16_t Bytes) {
  if (Offset.Size == Bytes)
    return true;
  return Offset.Size && Offset.Size < Bytes && Offset.Size < 8 &&
         (Offset.ConstVal >> (Offset.Size * 8 - 1)) == 0;
}

void defineGoClosureContext(MedFunc &Func, uint64_t Register) {
  defineGoRegisterValue(Func, Register, Intrinsic::GoClosureContext,
                        /*AfterCalls=*/false);
}

void passGoClosureContexts(MedFunc &Func, uint64_t Register,
                           llvm::function_ref<bool(va_t)> CalleeTakesContext) {
  const auto IsCall = [](const MedOp &Op) {
    return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
  };
  if (llvm::none_of(Func.Blocks, [&](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, IsCall);
      }))
    return;
  // A variable as MedVar compares it.
  using Key = std::tuple<int, int, int>;
  const auto KeyOf = [](const MedVar &V) {
    return Key{static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  // The copies, loads and constant offsets that define the function's
  // variables, each defined once in SSA form, by the operands each reads.
  struct Definition {
    NdOp Opcode;
    MedVar Operand;
    std::optional<int64_t> Offset;
  };
  std::map<Key, Definition> Defs;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.NumInputs < 1 || Op.Output.isConst() || Op.Output.Id < 0)
        continue;
      if (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::LOAD) {
        Defs[KeyOf(Op.Output)] = {Op.Opcode, Op.Inputs[0], std::nullopt};
      } else if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
                 Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
                 Op.Output.Size == GoroutineBytes &&
                 exactOffset(Op.Inputs[1], Op.Output.Size)) {
        const auto Constant = static_cast<int64_t>(Op.Inputs[1].ConstVal);
        Defs[KeyOf(Op.Output)] = {Op.Opcode, Op.Inputs[0],
                                  Op.Opcode == NdOp::INT_ADD ? Constant
                                                             : -Constant};
      }
    }
  const auto ThroughCopies = [&](MedVar V) {
    for (unsigned Steps = 0; Steps < 16 && !V.isConst(); ++Steps) {
      const auto Def = Defs.find(KeyOf(V));
      if (Def == Defs.end() || Def->second.Opcode != NdOp::COPY)
        break;
      V = Def->second.Operand;
    }
    return V;
  };
  // An address as a base and a constant offset from it, through copies and
  // constant additions: the code word a call loads from `[rsp+8]` is the
  // word of the closure whose address `lea rdx, [rsp+8]` set.
  const auto AddressOf = [&](MedVar V) {
    int64_t Offset = 0;
    for (unsigned Steps = 0; Steps < 16 && !V.isConst(); ++Steps) {
      const auto Def = Defs.find(KeyOf(V));
      if (Def == Defs.end() || Def->second.Opcode == NdOp::LOAD)
        break;
      if (Def->second.Offset)
        Offset += *Def->second.Offset;
      V = Def->second.Operand;
    }
    return std::pair{V, Offset};
  };
  // Whether \p Call goes through the func value \p Context holds: its
  // target is the word at that value's address.
  const auto ThroughFuncValue = [&](const MedOp &Call, const MedVar &Context) {
    const MedVar Target = ThroughCopies(Call.Inputs[0]);
    if (Target.isConst())
      return false;
    const auto Load = Defs.find(KeyOf(Target));
    if (Load == Defs.end() || Load->second.Opcode != NdOp::LOAD)
      return false;
    return AddressOf(Load->second.Operand) == AddressOf(Context);
  };
  const auto TakesContext = [&](const MedOp &Call, const MedVar &Context) {
    if (Call.NumInputs < 1)
      return false;
    if (Call.Opcode == NdOp::INDIR_CALL)
      return ThroughFuncValue(Call, Context);
    return Call.Inputs[0].isConst() &&
           CalleeTakesContext(Call.Inputs[0].ConstVal);
  };

  // The value of the context register where each block begins: the version
  // every path to it last set with no call since, which Go's compiler sets
  // at a defer statement for the call at the function's exit, blocks later.
  // A call leaves the register unknown, and so do the entry and a block an
  // exception enters.
  struct Reaching {
    enum State : uint8_t { Unset, Known, None } Kind = Unset;
    MedVar Value;
    bool operator==(const Reaching &Other) const {
      return Kind == Other.Kind && (Kind != Known || Value == Other.Value);
    }
  };
  const auto Meet = [](Reaching A, const Reaching &B) {
    if (A.Kind == Reaching::Unset)
      return B;
    if (B.Kind == Reaching::Unset)
      return A;
    if (A.Kind == Reaching::Known && B.Kind == Reaching::Known &&
        A.Value == B.Value)
      return A;
    return Reaching{Reaching::None, MedVar{}};
  };
  const auto Sets = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == Register && V.Id >= 0;
  };
  std::map<int, size_t> IndexOf;
  for (size_t I = 0; I < Func.Blocks.size(); ++I)
    IndexOf[Func.Blocks[I].Id] = I;
  std::vector<Reaching> In(Func.Blocks.size()), Out(Func.Blocks.size());
  // What the block leaves in the register from \p Entry, and, with \p Calls,
  // at each call the value it is entered with.  A join of the register's
  // versions is a context only where each version is the one its
  // predecessor set: arm64 joins every register, and a version the entry or
  // a call left there is none.  A predecessor not yet visited stays
  // optimistic, as the iteration only lowers states.
  const auto Transfer = [&](const MedBlock &Block, Reaching Entry,
                            std::vector<std::pair<size_t, Reaching>> *Calls) {
    for (const PhiNode &Phi : Block.Phis) {
      if (!Sets(Phi.Output))
        continue;
      bool Joins = Phi.Output.Size == GoroutineBytes && !Phi.ExceptionalEntry;
      for (const auto &[Pred, Arg] : Phi.Args) {
        const auto P = IndexOf.find(Pred);
        if (!Joins || P == IndexOf.end()) {
          Joins = false;
          break;
        }
        const Reaching &From = Out[P->second];
        Joins = From.Kind == Reaching::Unset ||
                (From.Kind == Reaching::Known && From.Value == Arg);
      }
      Entry = Joins ? Reaching{Reaching::Known, Phi.Output}
                    : Reaching{Reaching::None, MedVar{}};
    }
    Reaching State = Entry;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (IsCall(Op)) {
        if (Calls)
          Calls->emplace_back(I, State);
        State = Reaching{Reaching::None, MedVar{}};
      } else if (Sets(Op.Output)) {
        State = Op.Output.Size == GoroutineBytes
                    ? Reaching{Reaching::Known, Op.Output}
                    : Reaching{Reaching::None, MedVar{}};
      }
    }
    return State;
  };
  const auto Root = [&](size_t I) {
    return I == 0 || Func.Blocks[I].Preds.empty() ||
           !Func.Blocks[I].ExceptionalPreds.empty();
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      Reaching Entry;
      if (Root(I)) {
        Entry = Reaching{Reaching::None, MedVar{}};
      } else {
        for (const int Pred : Func.Blocks[I].Preds)
          if (const auto P = IndexOf.find(Pred); P != IndexOf.end())
            Entry = Meet(Entry, Out[P->second]);
          else
            Entry = Reaching{Reaching::None, MedVar{}};
      }
      const Reaching Leaves = Transfer(Func.Blocks[I], Entry, nullptr);
      if (!(Entry == In[I]) || !(Leaves == Out[I])) {
        In[I] = Entry;
        Out[I] = Leaves;
        Changed = true;
      }
    }
  }

  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    MedBlock &Block = Func.Blocks[B];
    std::vector<std::pair<size_t, Reaching>> Calls;
    Transfer(Block, In[B], &Calls);
    // Each call that takes a context, by its index, and the context.
    std::vector<std::pair<size_t, MedVar>> HandOvers;
    // A static closure, a constant address of a word holding its code,
    // captures nothing and reads no context: handing its address over would
    // only name it as data, which made LLVM C take the call through it for
    // a direct call of its function whose results it reads otherwise.
    for (const auto &[Index, Context] : Calls)
      if (Context.Kind == Reaching::Known &&
          !ThroughCopies(Context.Value).isConst() &&
          TakesContext(Block.Ops[Index], Context.Value))
        HandOvers.emplace_back(Index, Context.Value);
    if (HandOvers.empty())
      continue;
    std::vector<MedOp> Ops;
    Ops.reserve(Block.Ops.size() + HandOvers.size());
    size_t Next = 0;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      if (Next < HandOvers.size() && HandOvers[Next].first == I) {
        MedOp Pass;
        Pass.Opcode = NdOp::INTRINSIC;
        Pass.Addr = Block.Ops[I].Addr;
        Pass.Output = MedVar{};
        Pass.Output.Id = -1;
        Pass.addInput(MedVar::makeConst(
            static_cast<uint64_t>(Intrinsic::GoSetClosureContext), 2));
        Pass.addInput(HandOvers[Next].second);
        Ops.push_back(std::move(Pass));
        ++Next;
      }
      Ops.push_back(std::move(Block.Ops[I]));
    }
    Block.Ops = std::move(Ops);
  }
}
} // namespace neverd
