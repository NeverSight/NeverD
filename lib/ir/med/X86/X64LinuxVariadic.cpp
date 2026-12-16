//===- X64LinuxVariadic.cpp - Linux integer va_list frames ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recover the GPR-only kernel va_start expansion before projecting C. The
/// absence of an SSE save area is not evidence of six named parameters.
//===----------------------------------------------------------------------===//

#include "../abi/MedABIPassDetail.h"
#include "../pass/MedScalarBounds.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86LinuxFormat.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace neverd {
namespace {

struct KernelVaList {
  MedBlock *Init = nullptr;
  MedOp *GP = nullptr;
  MedOp *Overflow = nullptr;
  MedOp *Save = nullptr;
  int64_t Base = 0;
  int64_t Registers = 0;
};

bool clearsOffsetWord(const MedOp &Op) {
  return Op.Opcode == NdOp::STORE && Op.Inputs[1].isConst() &&
         Op.Inputs[1].Size == 8 && Op.Inputs[1].ConstVal == 0 &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Op.MemoryOrdering == NdMemoryOrdering::None;
}

// The three stores can be scheduled in any order. Match one uninterrupted
// group within one block; in particular, never assemble fields from
// different arms of a logging guard.
std::optional<KernelVaList>
findKernelVaList(MedFunc &F, unsigned Fixed, EntryStackOffsetProof &Offsets,
                 llvm::function_ref<bool(const MedOp &)> ContextAccess) {
  std::optional<KernelVaList> Result;
  for (auto &B : F.Blocks) {
    MedOp *First = nullptr, *Second = nullptr;
    for (auto &Op : B.Ops) {
      if (Op.Dead)
        continue;
      // The compiler can schedule a read of the caller's context
      // between stores to the private va_list. Never cross a call.
      if (Second && Op.Opcode == NdOp::LOAD && ContextAccess(Op))
        continue;
      if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INTRINSIC) {
        First = Second = nullptr;
        continue;
      }
      if (Op.Opcode != NdOp::STORE)
        continue;
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None) {
        First = Second = nullptr;
        continue;
      }
      // Stack auto-initialization can clear the offset word after
      // overflow_arg_area but before gp_offset. Keep the store. The
      // overlap check below still rejects overwriting a live field.
      if (Second && clearsOffsetWord(Op) && Offsets.offset(Op.Inputs[0]))
        continue;
      // A wrapper can set va_format.va = &args just after writing
      // args.overflow_arg_area. Keep that store: it takes the address
      // without reading the list. Require a separate local word and
      // an entry-block lifetime; a guarded list must not escape.
      if (Second && &B == &F.Blocks.front() && Op.Inputs[1].Size == 8 &&
          Second->Inputs[1].Size == 8 &&
          Offsets.offset(Second->Inputs[1]) == 8) {
        const auto Base = Offsets.offset(Op.Inputs[1]);
        const auto At = Offsets.offset(Op.Inputs[0]);
        if (Base && *Base <= -24 && At && *At <= -8 &&
            (*At + 8 <= *Base || *At >= *Base + 24) &&
            Offsets.offset(Second->Inputs[0]) == *Base + 8)
          continue;
      }
      MedOp *Group[] = {First, Second, &Op};
      First = Second;
      Second = &Op;
      if (!Group[0])
        continue;
      KernelVaList V;
      V.Init = &B;
      for (MedOp *Store : Group) {
        const auto &Value = Store->Inputs[1];
        const auto Dest = Offsets.offset(Store->Inputs[0]);
        if (!Dest || *Dest % 8)
          break;
        if (Value.Size == 4 && Value.isConst() && Value.ConstVal == Fixed * 8 &&
            *Dest <= -24) {
          V.GP = Store;
          V.Base = *Dest;
        } else if (Value.Size == 8) {
          const auto Address = Offsets.offset(Value);
          if (Address == 8)
            V.Overflow = Store;
          else if (Address && *Address <= -48 && *Address % 8 == 0) {
            V.Save = Store;
            V.Registers = *Address;
          }
        }
      }
      if (!V.GP || !V.Overflow || !V.Save || V.Registers < V.Base + 24 ||
          Offsets.offset(V.Overflow->Inputs[0]) != V.Base + 8 ||
          Offsets.offset(V.Save->Inputs[0]) != V.Base + 16)
        continue;
      if (Result)
        return std::nullopt;
      Result = V;
    }
  }
  return Result;
}

} // namespace

void recoverX64LinuxVaList(MedFunc &F, const BinaryImage &Image) {
  const auto *Log = x86LinuxLogger(&Image, F.Entry);
  if (!Log || Image.Arch != Arch::X64 || F.SkippedSSA || F.SourceTypeHint ||
      F.SourceParametersBound || F.Blocks.empty() ||
      F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() || !F.CompleteLiftCoverage ||
      F.VariadicOverflowCount || F.IsVariadic || F.ExceptionMetadata)
    return;
  const auto Regs =
      getTargetRegInfo(Arch::X64).integerParamRegs(BinaryFormat::ELF);
  const unsigned Fixed = Log->FixedCount;
  if (!Fixed || Fixed >= Regs.size() || F.Params.size() != Regs.size())
    return;
  for (size_t I = 0; I < Regs.size(); ++I)
    if (F.Params[I].RegOff != Regs[I] || (I >= Fixed && F.Params[I].Size != 8))
      return;

  EntryStackOffsetProof Offsets(F, Arch::X64, BinaryFormat::ELF);
  MedDefSiteIndex Defs(F);
  auto NamedBase = [&](MedVar Address) {
    if (auto Def = Defs.find(Address);
        Def.Op && !Def.Ambiguous && Def.Op->Opcode == NdOp::INT_ADD &&
        Def.Op->NumInputs == 2 && Def.Op->Inputs[1].isConst())
      Address = Def.Op->Inputs[0];
    if (Address.Kind == MedVar::Reg || Address.Kind == MedVar::Param)
      for (unsigned I = 0; I < Fixed; ++I)
        if (Address.Id == F.Params[I].Id &&
            Address.SSAVer == F.Params[I].SSAVer)
          return I;
    return Fixed;
  };
  // A fixed field of the incoming object is disjoint from the
  // callee's own frame. This says nothing about a pointer loaded from
  // that object, or about the value stored through it.
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  auto ContextAccess = [&](const MedOp &Op) {
    return (Log->Form == Prefix::Context || Log->Form == Prefix::LogLevel ||
            Log->Form == Prefix::ContextOffset) &&
           Fixed > 1 &&
           Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Op.MemoryOrdering == NdMemoryOrdering::None &&
           NamedBase(Op.Inputs[0]) == 0;
  };
  const auto V = findKernelVaList(F, Fixed, Offsets, ContextAccess);
  if (!V)
    return;
  // The fs_context logger also indexes its array of message pointers.
  // Require the incoming object itself, a scaled word index and a bound
  // on every path; a pointer loaded out of that object is not the base.
  llvm::SmallVector<MedVar, 2> MessageIndices;
  auto MessageSlot = [&](const MedOp &Op, unsigned Bytes) {
    if (Log->Form != Prefix::LogLevel || Bytes != 8 ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    const auto Field = Defs.find(Op.Inputs[0]);
    if (!Field.Op || Field.Ambiguous || Field.Op->Opcode != NdOp::INT_ADD ||
        !Field.Op->Inputs[1].isConst() ||
        Field.Op->Inputs[1].ConstVal > UINT32_MAX)
      return false;
    const auto Base = Defs.find(Field.Op->Inputs[0]);
    if (!Base.Op || Base.Ambiguous || Base.Op->Opcode != NdOp::INT_ADD ||
        NamedBase(Base.Op->Inputs[0]) != 0)
      return false;
    const auto Scale = Defs.find(Base.Op->Inputs[1]);
    if (!Scale.Op || Scale.Ambiguous || Scale.Op->Opcode != NdOp::INT_MULT ||
        !Scale.Op->Inputs[1].isConst() || Scale.Op->Inputs[1].ConstVal != Bytes)
      return false;
    const auto &Index = Scale.Op->Inputs[0];
    const auto Def = Defs.find(Index);
    if (Def.Ambiguous)
      return false;
    if (!Def.Phi) {
      MessageIndices.push_back(Index);
    } else {
      // Full and non-full buffer paths can mask the index separately.
      // A recursive join or any unproved arm still has no scalar bound.
      if (Def.Phi->Args.empty() ||
          Def.Phi->Args.size() != Def.Block->Preds.size())
        return false;
      for (const auto &[Pred, Value] : Def.Phi->Args)
        MessageIndices.push_back(Value);
    }
    return true;
  };
  llvm::SmallVector<MedOp *, 6> Spills(Regs.size(), nullptr);
  llvm::SmallVector<MedOp *, 6> Seeds;
  auto Anonymous = [&](const MedVar &Arg) -> std::optional<size_t> {
    if (Arg.Kind != MedVar::Reg && Arg.Kind != MedVar::Param)
      return std::nullopt;
    for (size_t I = Fixed; I < Regs.size(); ++I)
      if (Arg.Id == F.Params[I].Id && Arg.SSAVer == F.Params[I].SSAVer)
        return I;
    return std::nullopt;
  };
  const int64_t Begin = V->Registers + Fixed * 8;
  const int64_t End = V->Registers + 48;
  const auto InArea = [&](const MedVar &Value) {
    if (Value.Size != 8 || Value.isConst())
      return false;
    const auto At = Offsets.offset(Value);
    return At && *At >= V->Registers && *At < End;
  };
  auto &Entry = F.Blocks.front();
  const bool Guarded = V->Init != &Entry;
  // A conditional va_start must end on its own path. Require one
  // returning consumer in the same block, after the complete initializer.
  MedOp *Consumer = nullptr;
  // Nested guards may merge unnamed inputs or a register holding the
  // save base with call clobbers. Compute their forward phi closure
  // once; remove it only if no value escapes to a non-phi user.
  using Key = std::pair<int, int>;
  const auto key = [](const MedVar &V) { return Key{V.Id, V.SSAVer}; };
  llvm::SmallDenseSet<Key, 8> Joins;
  llvm::SmallVector<Key, 8> Work;
  auto Enqueue = [&](Key K) {
    if (Joins.insert(K).second)
      Work.push_back(K);
  };
  // A save pointer materialized in a GPR may also seed a low-word
  // view on a cold edge. Treat it like an unused spill join, but
  // only if neither the view nor any of its phis is observed.
  auto SaveView = [&](const MedOp &Op) {
    return Op.Opcode == NdOp::SUBBYTES && Op.Inputs[0] == V->Save->Inputs[1] &&
           Op.Inputs[1].isConst() && !Op.Inputs[1].ConstVal;
  };
  for (auto &Op : Entry.Ops)
    if (!Op.Dead && SaveView(Op)) {
      Enqueue(key(Op.Output));
      Seeds.push_back(&Op);
    }
  for (const auto &B : F.Blocks)
    for (const auto &Phi : B.Phis)
      if (llvm::any_of(Phi.Args, [&](const auto &A) {
            return Anonymous(A.second).has_value() || InArea(A.second);
          }))
        Enqueue(key(Phi.Output));
  auto Joined = [&](const MedVar &V) {
    return !Joins.empty() && V.Id >= 0 && Joins.contains(key(V));
  };
  if (!Joins.empty()) {
    llvm::SmallDenseMap<Key, llvm::SmallVector<Key, 2>, 8> Users;
    for (const auto &B : F.Blocks)
      for (const auto &Phi : B.Phis)
        for (const auto &[Pred, Value] : Phi.Args)
          if (!Value.isConst() && Value.Id >= 0)
            Users[key(Value)].push_back(key(Phi.Output));
    while (!Work.empty())
      if (const auto It = Users.find(Work.pop_back_val()); It != Users.end())
        for (Key Next : It->second)
          Enqueue(Next);
    for (const auto &Kill : F.CallClobbers)
      if (Joined(Kill.PreservedInput))
        return;
    for (const auto &Candidate : F.StructReturnCandidates)
      if (llvm::any_of(Candidate.Fields, Joined))
        return;
  }
  // A guard may traverse the logger's input objects, e.g. a chain
  // of parent descriptors or a table indexed by an object field. Walk
  // the address dependencies once, including every phi arm. A stack
  // reload, an implicit input or an opaque result cannot certify that
  // the load is independent of the private register-save area.
  llvm::SmallDenseSet<Key, 16> Checked;
  auto ExternalValue = [&](const MedVar &Root) {
    llvm::SmallVector<MedVar, 8> Pending{Root};
    while (!Pending.empty()) {
      const auto Value = Pending.pop_back_val();
      if (Value.isConst() || NamedBase(Value) != Fixed)
        continue;
      if (Value.Id < 0)
        return false;
      if (!Checked.insert(key(Value)).second)
        continue;
      if (Offsets.offset(Value))
        return false;
      const auto Def = Defs.find(Value);
      if (Def.Ambiguous)
        return false;
      if (Def.Phi) {
        if (Def.Phi->Args.empty() ||
            Def.Phi->Args.size() != Def.Block->Preds.size())
          return false;
        for (const auto &[Pred, Input] : Def.Phi->Args)
          Pending.push_back(Input);
        continue;
      }
      if (!Def.Op || Def.Op->Dead || !Def.Op->NumInputs)
        return false;
      const auto &Op = *Def.Op;
      switch (Op.Opcode) {
      case NdOp::CALL:
        if (!Op.Inputs[0].isConst() || Op.NumInputs == 1)
          return false;
        break;
      case NdOp::LOAD:
        if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None)
          return false;
        break;
      case NdOp::COPY:
        if (Op.Inputs[0] == Value)
          return false;
        break;
      case NdOp::SUBBYTES:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_MULT:
      case NdOp::INT_LEFT:
      case NdOp::INT_AND:
        break;
      default:
        return false;
      }
      Pending.append(Op.Inputs.begin(), Op.Inputs.begin() + Op.NumInputs);
    }
    return true;
  };
  bool HasReturn = false;
  for (auto &B : F.Blocks) {
    if (!B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
        (&B != &F.Blocks.front() && B.Preds.empty()))
      return;
    bool Before = &B == &Entry;
    unsigned Fields = 0;
    for (auto &Op : B.Ops) {
      if (Op.Dead)
        continue;
      const bool Initializer =
          &Op == V->GP || &Op == V->Overflow || &Op == V->Save;
      if (Initializer) {
        ++Fields;
        Before = false;
      }
      // Calls before initialization or after the consumer need not
      // consume the list (e.g. releasing the scanned input). Check all
      // argument uses against the one consumer below.
      if (Guarded && &B == V->Init &&
          (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
        if (Op.DoesNotReturn || !Op.NumInputs)
          return;
        if (Fields == 3 && !Consumer)
          Consumer = &Op;
        else if ((Fields && !Consumer) ||
                 !llvm::all_of(
                     llvm::ArrayRef(Op.Inputs).take_front(Op.NumInputs),
                     ExternalValue))
          return;
      }
      if (Op.IsTailCall)
        return;
      if (Op.Opcode == NdOp::RETURN) {
        if (&Op != &B.Ops.back() || Before)
          return;
        HasReturn = true;
      }
      // No part of the old save area can be read separately or have a
      // second purpose. The compiler will now provide it in its own frame.
      if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        const auto At = Offsets.offset(Op.Inputs[0]);
        const auto Bytes =
            Op.Opcode == NdOp::STORE ? Op.Inputs[1].Size : Op.Output.Size;
        // Retain context accesses. An escaping va_list or register
        // save pointer is not an ordinary field update.
        if (!At && !ContextAccess(Op) && !MessageSlot(Op, Bytes) &&
            !(Guarded && Op.Opcode == NdOp::LOAD &&
              Op.MemoryOrdering == NdMemoryOrdering::None &&
              ExternalValue(Op.Inputs[0])))
          return;
        if (!At && Op.Opcode == NdOp::STORE && Offsets.offset(Op.Inputs[1]))
          return;
        if (At && !Before && *At < V->Base + 24 && *At > V->Base - Bytes &&
            !Initializer &&
            !(*At == V->Base && &B == V->Init && &Op < V->GP &&
              clearsOffsetWord(Op)))
          return;
        if (At && *At < End && *At > Begin - Bytes &&
            (Op.Opcode != NdOp::STORE || !Anonymous(Op.Inputs[1])))
          return;
      }
      for (unsigned K = 0; K < Op.NumInputs; ++K) {
        // The spill block may only feed address arithmetic and the
        // matched store of reg_save_area. Do not lose an escaped pointer.
        if (InArea(Op.Inputs[K]) && !(&B == &Entry && SaveView(Op)) &&
            !(Op.Opcode == NdOp::STORE && (K == 0 || &Op == V->Save)) &&
            Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ADD &&
            Op.Opcode != NdOp::INT_SUB)
          return;
        if (Joined(Op.Inputs[K]))
          return;
        const auto N = Anonymous(Op.Inputs[K]);
        if (!N)
          continue;
        if (Before && Op.Opcode == NdOp::COPY && Op.Output == Op.Inputs[K]) {
          Seeds.push_back(&Op);
          continue;
        }
        if (!Before || Op.Opcode != NdOp::STORE || K != 1 ||
            Op.Inputs[1].Size != 8 || Spills[*N] ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Offsets.offset(Op.Inputs[0]) != V->Registers + int64_t(*N) * 8)
          return;
        Spills[*N] = &Op;
      }
    }
  }
  if (!HasReturn || (Guarded && !Consumer))
    return;
  // include/linux/fs_context.h: one bit per buffer slot in need_free.
  if (!MessageIndices.empty())
    for (auto Upper : unsignedScalarUpperBounds(F, Image, MessageIndices))
      if (!Upper || *Upper >= 8)
        return;
  bool Observed =
      Guarded && llvm::any_of(llvm::ArrayRef(Consumer->Inputs)
                                  .take_front(Consumer->NumInputs)
                                  .drop_front(),
                              [&](const MedVar &Arg) {
                                return Offsets.offset(Arg) == V->Base;
                              });
  for (const auto &Call : F.CallInfos)
    for (const auto &Arg : Call.Args) {
      if (Anonymous(Arg) || InArea(Arg) || Joined(Arg))
        return;
      if (Guarded && Call.BlockId == V->Init->Id &&
          Call.OpIdx != Consumer - V->Init->Ops.data() && !ExternalValue(Arg))
        return;
      if (Guarded && Offsets.offset(Arg) == V->Base) {
        if (Call.BlockId != V->Init->Id ||
            Call.OpIdx != Consumer - V->Init->Ops.data())
          return;
        Observed = true;
      }
    }
  if (Guarded && !Observed)
    return;
  for (size_t I = Fixed; I < Regs.size(); ++I)
    if (!Spills[I])
      return;

  const auto List = V->GP->Inputs[0];
  auto Lifetime = [&](Intrinsic Id, const MedOp &At) {
    MedOp Op;
    Op.Addr = At.Addr;
    Op.OriginSeq = At.OriginSeq;
    Op.Opcode = NdOp::INTRINSIC;
    Op.addInput(MedVar::makeConst(static_cast<unsigned>(Id), 2));
    Op.addInput(List);
    return Op;
  };
  // DCE must keep stores. Replace the entire proved prologue now,
  // before the two C paths diverge, and retain every call's position.
  llvm::SmallPtrSet<const MedOp *, 16> Replaced(Seeds.begin(), Seeds.end());
  Replaced.insert(V->Overflow);
  Replaced.insert(V->Save);
  Replaced.insert(Spills.begin() + Fixed, Spills.end());
  *V->GP = Lifetime(Intrinsic::X86LinuxVaStart, *V->GP);
  if (Guarded) {
    // Replace the two pointer stores with the list lifetime's endpoint
    // after the consumer. Its address still denotes the original list.
    const auto Index = Consumer - V->Init->Ops.data();
    auto EndOp = Lifetime(Intrinsic::X86LinuxVaEnd, *Consumer);
    Replaced.erase(V->Overflow);
    Replaced.erase(V->Save);
    for (auto &CI : F.CallInfos)
      if (CI.BlockId == V->Init->Id && CI.OpIdx >= Index)
        CI.OpIdx -= CI.OpIdx == Index ? 2 : 1;
    llvm::erase_if(V->Init->Ops, [&](const MedOp &Op) {
      return &Op == V->Overflow || &Op == V->Save;
    });
    V->Init->Ops.insert(V->Init->Ops.begin() + Index - 1, std::move(EndOp));
  }
  for (auto &CI : F.CallInfos)
    if (CI.BlockId == Entry.Id)
      CI.OpIdx -= llvm::count_if(Replaced, [&](const MedOp *Op) {
        return Op - Entry.Ops.data() < CI.OpIdx;
      });
  llvm::erase_if(Entry.Ops,
                 [&](const MedOp &Op) { return Replaced.contains(&Op); });
  if (!Joins.empty())
    for (auto &B : F.Blocks)
      llvm::erase_if(B.Phis,
                     [&](const PhiNode &P) { return Joined(P.Output); });
  F.Params.resize(Fixed);
  if (F.TypedParams.size() > Fixed)
    F.TypedParams.resize(Fixed);
  // A wrapper can forward a format or a level string without reading
  // it. Keep the external pointer contract on a co-selected definition
  // too, or LLVM can fold the address round trip to a stale image VA.
  if (F.TypedParams.size() == Fixed)
    for (unsigned I = 0; I < Fixed; ++I) {
      auto &Type = F.TypedParams[I].Type;
      if (!Type || Type->Kind != NdTypeKind::Int ||
          Type->Size != Image.getPointerSize())
        continue;
      auto Expected = x86LinuxLoggerParameter(*Log, I, Image.getPointerSize());
      if (Expected->Kind == NdTypeKind::Ptr)
        Type = std::move(Expected);
    }
  F.IsVariadic = true;
  F.NativeIntegerVaList = true;
  if (Guarded)
    return;
  for (auto &B : F.Blocks)
    if (!B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN)
      B.Ops.insert(B.Ops.end() - 1,
                   Lifetime(Intrinsic::X86LinuxVaEnd, B.Ops.back()));
}

} // namespace neverd
