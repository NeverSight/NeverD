//===- MedDCE.cpp - Dead code elimination for MedIR --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Register-level dead code elimination: seeds liveness from returns,
/// calls, and PHI nodes, then propagates backward through the def-use
/// chain to remove provably dead operations.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedDCE.h"

#include "../X86/I386RegisterSetup.h"
#include "../abi/MedABIPassDetail.h"
#include "MedLiveValues.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedProbingLoads.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86RegistrationSEHParentExit.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

namespace {
// DCE indexes only nonnegative definition ids. Reserve negative ids instead
// of DenseMap's default INT_MAX pair, which is a valid id/version here.
struct DCEValueKeyInfo : llvm::DenseMapInfo<std::pair<int, int>> {
  static constexpr std::pair<int, int> getEmptyKey() { return {-1, -1}; }
  static constexpr std::pair<int, int> getTombstoneKey() { return {-2, -2}; }
};

// A full-width nonzero count guarantees at least one comparison, regardless
// of the incoming ZF. A test of the enclosing register is not sufficient for
// an address-size override: the low part alone may still be zero.
bool nonemptyRep(const MedFunc &Func, const MedBlock &B, const MedVar &Count,
                 const auto &BlockById) {
  if (Count.isConst())
    return (Count.ConstVal &
            llvm::maskTrailingOnes<uint64_t>(Count.Size * 8)) != 0;
  if (Count.Id < 0 || B.isFunctionEntry(Func.Entry) || B.Preds.size() != 1 ||
      !B.ExceptionalPreds.empty() || B.Role != MedBlockRole::Machine)
    return false;
  const auto *Pred = BlockById(B.Preds.front());
  if (!Pred || Pred->Succs.size() != 2 || Pred->Ops.size() < 2 ||
      !Pred->ExceptionalSuccs.empty())
    return false;
  const auto &Branch = Pred->Ops.back();
  const auto &Test = Pred->Ops[Pred->Ops.size() - 2];
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
      !Branch.Inputs[0].isConst() ||
      (Test.Opcode != NdOp::INT_EQUAL && Test.Opcode != NdOp::INT_NOTEQUAL) ||
      Test.NumInputs != 2 || Test.Output != Branch.Inputs[1] ||
      Test.Inputs[0] != Count || Test.Inputs[0].Size != Count.Size ||
      !Test.Inputs[1].isConst() || Test.Inputs[1].ConstVal != 0)
    return false;
  const auto Target = Branch.Inputs[0].ConstVal;
  const auto &Succs = Pred->Succs;
  if (!llvm::is_contained(Succs, B.Id))
    return false;
  const auto *Other =
      BlockById(Succs.front() == B.Id ? Succs.back() : Succs.front());
  return Other && Other->Role == MedBlockRole::Machine &&
         B.StartAddr != Other->StartAddr &&
         Target == (Test.Opcode == NdOp::INT_NOTEQUAL ? B.StartAddr
                                                      : Other->StartAddr);
}

// Normal completion of a nonempty SCAS/CMPS replaces all arithmetic flags.
// Peel only the arithmetic contributions of X86LiftRepState's status pack;
// DF selects the memory traversal and must survive, even when nonconstant.
void trimRepStatus(const MedFunc &Func, const MedBlock &B, MedOp &Op, Arch A,
                   const auto &Defs, const auto &BlockById) {
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
  if (Id != Intrinsic::X86RepScasState && Id != Intrinsic::X86RepCmpsState)
    return;
  const auto Shape = x86RepMedShape(Op, A);
  const auto &Count = Op.Inputs[Id == Intrinsic::X86RepScasState ? 2 : 3];
  if (!B.ExceptionalSuccs.empty() || !x86RepShapeIsValid(Id, Shape) ||
      x86RepControl(Id, A, *Shape.Descriptor)->AddressBytes != Count.Size ||
      !nonemptyRep(Func, B, Count, BlockById))
    return;
  auto Definition = [&](const MedVar &V) -> const MedOp * {
    if (V.Id < 0)
      return nullptr;
    const auto It = Defs.find({V.Id, V.SSAVer});
    if (It == Defs.end() || It->second.size() != 1)
      return nullptr;
    const auto *D = It->second.front();
    return D->Output == V && D->Output.Size == V.Size ? D : nullptr;
  };
  auto Def = [&](const MedVar &V, NdOp Opcode) -> const MedOp * {
    const auto *D = V.Kind == MedVar::Temp ? Definition(V) : nullptr;
    return D && D->Addr == Op.Addr && D->Opcode == Opcode ? D : nullptr;
  };
  // A flag is 0 or 1, whether the pack tests it or reads the comparison that
  // set it.
  auto TruthValue = [&](MedVar V) {
    for (unsigned Step = 0; Step < limits::ir::kMaxFlagValueSteps; ++Step) {
      if (V.isConst())
        return V.ConstVal <= 1;
      const auto *D = Definition(V);
      if (!D || D->Opcode != NdOp::COPY || D->NumInputs != 1)
        return D && yieldsTruthValue(D->Opcode);
      V = D->Inputs[0];
    }
    return false;
  };
  auto ArithmeticOnly = [&](const MedVar &V) {
    if (V.isConst())
      return !(V.ConstVal & ~uint64_t(X86RepFlagsMask));
    const auto *Shift = Def(V, NdOp::INT_LEFT);
    if (!Shift || !Shift->Inputs[1].isConst() ||
        !llvm::is_contained(X86RepFlagBits, Shift->Inputs[1].ConstVal))
      return false;
    const auto *Wide = Def(Shift->Inputs[0], NdOp::INT_ZEXT);
    return Wide && TruthValue(Wide->Inputs[0]);
  };
  auto &Status = Op.Inputs[4];
  for (unsigned I = 0; I != X86RepFlagBits.size(); ++I) {
    const auto *Or = Def(Status, NdOp::INT_OR);
    if (!Or || Or->Inputs[0].Size != Status.Size ||
        !ArithmeticOnly(Or->Inputs[1]))
      break;
    Status = Or->Inputs[0];
  }
}

// A device access is observable even when the value is dead. An address can
// still be a copy of an immutable literal or a displacement from that copy.
// Only follow one unambiguous ARM word at each step. Arithmetic wraps at 32
// bits.
std::optional<uint32_t> deviceAddress(const BinaryImage &Image,
                                      const MedVar &Value, const auto &Defs,
                                      const auto &Phis, unsigned Depth) {
  if (Value.Size != sizeof(uint32_t))
    return std::nullopt;
  if (Value.isConst())
    return static_cast<uint32_t>(Value.ConstVal);
  if (!Depth || Value.Id < 0)
    return std::nullopt;
  const auto Key = std::make_pair(Value.Id, Value.SSAVer);
  const auto It = Defs.find(Key);
  if (It == Defs.end() || It->second.size() != 1 || Phis.count(Key))
    return std::nullopt;
  const MedOp &Op = *It->second.front();
  if (Op.Output.Size != Value.Size || Op.SourceObserved ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return std::nullopt;
  const auto Follow = [&](const MedVar &Input) {
    return deviceAddress(Image, Input, Defs, Phis, Depth - 1);
  };
  if (Op.NumInputs == 1 && Op.Opcode == NdOp::COPY)
    return Follow(Op.Inputs[0]);
  if (Op.NumInputs == 1 && Op.Opcode == NdOp::LOAD) {
    const auto At = Follow(Op.Inputs[0]);
    if (!At || *At % sizeof(uint32_t))
      return std::nullopt;
    return Image.readImmutableARMLiteral(*At, Value.Size);
  }
  if (Op.NumInputs == 2 &&
      (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB)) {
    const bool Add = Op.Opcode == NdOp::INT_ADD;
    const unsigned Index = Add && Op.Inputs[0].isConst() ? 0 : 1;
    const auto &Delta = Op.Inputs[Index];
    if (Delta.isConst() && Delta.Size == Value.Size)
      if (const auto Base = Follow(Op.Inputs[1 - Index])) {
        const uint32_t Offset = Delta.ConstVal;
        return Add ? *Base + Offset : *Base - Offset;
      }
  }
  return std::nullopt;
}

// Whether the operation does more than compute its outputs.
bool isEssential(const MedOp &Op) {
  if (mipsScalarMedShapeIsValid(Op)) {
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
    if (mips::isPureScalarValue(Id))
      return false;
  }
  if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 1 &&
      Op.Inputs[0].isConst() &&
      intrinsicReadIsDiscardable(static_cast<Intrinsic>(Op.Inputs[0].ConstVal)))
    return false;
  return Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::ATOMIC_XCHG ||
         Op.Opcode == NdOp::ATOMIC_ADD || Op.Opcode == NdOp::ATOMIC_CMPXCHG ||
         Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
         Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::RETURN ||
         Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR ||
         Op.Opcode == NdOp::INDIR_BR || Op.SourceObserved ||
         Op.MemoryOrdering != NdMemoryOrdering::None ||
         Op.MemoryAddressSpace != NdMemoryAddressSpace::Default;
}
} // namespace

void LowToMedConverter::runDce(MedFunc &Func) {
  llvm::DenseSet<std::pair<int, int>, DCEValueKeyInfo> LiveDefs;

  const auto &TRI = getTargetRegInfo(TargetArch);
  const auto DefinesSP = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size && TRI.isStackPointer(V.RegOff);
  };
  bool HasStackPointerPhi = false;
  llvm::SmallVector<const MedOp *, 4> StackWrites;
  const bool CheckFrameRecord =
      TargetArch == Arch::AArch64 && SourceReturnProjectionEnabled;
  size_t FramePointerStores = 0;
  llvm::SmallDenseSet<uint64_t, 2> LinkCopies;

  // Distinct variable ids that name each register offset (its aliases).
  std::map<uint64_t, std::set<int>> RegOffVars;
  for (auto &Blk : Func.Blocks) {
    HasStackPointerPhi |= llvm::any_of(
        Blk.Phis, [&](const PhiNode &Phi) { return DefinesSP(Phi.Output); });
    for (auto &Op : Blk.Ops) {
      if (DefinesSP(Op.Output))
        StackWrites.push_back(&Op);
      if (CheckFrameRecord && Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
          Op.Inputs[1].Kind == MedVar::Reg && Op.Inputs[1].Size == 8 &&
          TRI.isFramePointer(Op.Inputs[1].RegOff))
        ++FramePointerStores;
      if (CheckFrameRecord && Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].Kind == MedVar::Reg &&
          TRI.isLinkRegister(Op.Inputs[0].RegOff) &&
          Op.Output.Kind == MedVar::Reg && Op.Output.Size == 8 &&
          TRI.isCalleeSaveReg(Op.Output.RegOff))
        LinkCopies.insert(Op.Output.RegOff);
      if (Op.Output.Kind == MedVar::Reg && Op.Output.Id >= 0)
        RegOffVars[Op.Output.RegOff].insert(Op.Output.Id);
      for (uint8_t I = 0; I < Op.NumInputs; ++I) {
        if (Op.Inputs[I].Kind == MedVar::Reg && Op.Inputs[I].Id >= 0)
          RegOffVars[Op.Inputs[I].RegOff].insert(Op.Inputs[I].Id);
      }
    }
  }
  for (const MedCallClobber &Clobber : Func.CallClobbers) {
    if (Clobber.Value.Kind == MedVar::Reg && Clobber.Value.Id >= 0)
      RegOffVars[Clobber.Value.RegOff].insert(Clobber.Value.Id);
    if (Clobber.PreservedPrefixSize > 0 &&
        Clobber.PreservedInput.Kind == MedVar::Reg &&
        Clobber.PreservedInput.Id >= 0)
      RegOffVars[Clobber.PreservedInput.RegOff].insert(
          Clobber.PreservedInput.Id);
  }

  // The live values whose definitions have not been looked at yet.
  std::vector<std::pair<int, int>> Worklist;
  auto MarkLive = [&](const MedVar &V) {
    const auto Mark = [&](int Id) {
      if (LiveDefs.insert({Id, V.SSAVer}).second)
        Worklist.push_back({Id, V.SSAVer});
    };
    if (V.Id >= 0) {
      Mark(V.Id);
      if (V.Kind == MedVar::Reg) {
        for (int AliasId : RegOffVars[V.RegOff]) {
          if (AliasId != V.Id)
            Mark(AliasId);
        }
      }
    }
  };

  // Whether \p Op writes all of the register of \p V, or calls a function that
  // may leave another value there.
  std::optional<llvm::DenseSet<std::pair<uint32_t, uint64_t>>> ClobberedAt;
  const auto Replaces = [&](const MedOp &Op, const MedVar &V) {
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == V.RegOff &&
        Op.Output.Size >= V.Size)
      return true;
    if (!Op.CallSiteId)
      return false;
    if (!ClobberedAt) {
      ClobberedAt.emplace();
      for (const MedCallClobber &Clobber : Func.CallClobbers)
        if (Clobber.Value.Kind == MedVar::Reg && !Clobber.PreservedPrefixSize)
          ClobberedAt->insert({Clobber.CallSiteId, Clobber.Value.RegOff});
    }
    return ClobberedAt->contains({Op.CallSiteId, V.RegOff});
  };

  // A nonlocal finally exit consumes the restored parent SP through the
  // runtime, even when no ordinary SSA use survives. Keep the exact source
  // definition and its dependencies for the later native contract check.
  if (const auto Exits = getRegistrationSEHParentExits(Func))
    for (const auto &[Id, Exit] : *Exits)
      MarkLive(Exit.Restore->Output);

  // Seed: return value registers in blocks containing RETURN
  for (auto &Blk : Func.Blocks) {
    bool HasReturn = false;
    for (auto &Op : Blk.Ops)
      if (Op.Opcode == NdOp::RETURN) {
        HasReturn = true;
        break;
      }
    if (!HasReturn)
      continue;

    for (auto &Phi : Blk.Phis) {
      if (Phi.Output.Kind == MedVar::Reg &&
          TRI.isReturnReg(Phi.Output.RegOff) && Phi.Output.Size > 0) {
        MarkLive(Phi.Output);
        for (auto &[PredId, Arg] : Phi.Args)
          MarkLive(Arg);
      }
    }

    // Mark both the last-in-program-order write to the return register *and*
    // the widest write.  The MedLLVMEmitter RETURN handler selects the widest
    // write as the return value (bug #152/#157), so the widest must stay live
    // even if an independent narrow sub-register write follows it.
    for (size_t I = 0; I < Blk.Ops.size(); ++I) {
      if (Blk.Ops[I].Opcode != NdOp::RETURN)
        continue;
      bool FoundInt = false, FoundFP = false, FoundHi = false;
      const MedVar *WidestInt = nullptr, *WidestFP = nullptr,
                   *WidestHi = nullptr;
      for (int J = static_cast<int>(I) - 1; J >= 0; --J) {
        auto &Prev = Blk.Ops[J];
        if (Prev.Output.Kind != MedVar::Reg || Prev.Output.Size == 0)
          continue;
        if (Prev.Output.RegOff == TRI.IntReturnReg) {
          if (!FoundInt) {
            MarkLive(Prev.Output);
            FoundInt = true;
          }
          if (!WidestInt || Prev.Output.Size > WidestInt->Size)
            WidestInt = &Prev.Output;
        }
        // High-half integer return register (i386 EDX, ARM32 R1): a 64-bit
        // return pairs it with the low half.  Keep its last/widest write live
        // so type inference and the RETURN emitter can splice both halves; a
        // dead high half (an i32 return) is removed later by LLVM.
        if (TRI.IntReturnReg2 != 0 && Prev.Output.RegOff == TRI.IntReturnReg2) {
          if (!FoundHi) {
            MarkLive(Prev.Output);
            FoundHi = true;
          }
          if (!WidestHi || Prev.Output.Size > WidestHi->Size)
            WidestHi = &Prev.Output;
        }
        if (TRI.hasFPReturnReg() && Prev.Output.RegOff == TRI.FPReturnReg) {
          if (!FoundFP) {
            MarkLive(Prev.Output);
            FoundFP = true;
          }
          if (!WidestFP || Prev.Output.Size > WidestFP->Size)
            WidestFP = &Prev.Output;
        }
      }
      if (WidestInt)
        MarkLive(*WidestInt);
      if (WidestHi)
        MarkLive(*WidestHi);
      if (WidestFP)
        MarkLive(*WidestFP);
    }

    // Keep the secondary multi-register return registers alive too (x86-64
    // XMM1, AArch64 V1..V3 / X1): a small struct returned by value across
    // multiple registers writes them, but the pass that re-types such a callee
    // to return the aggregate runs after DCE — so seed every candidate return
    // register's last + widest write here so the later aggregate RETURN can
    // find each field.  A genuinely dead extra write (a non-struct return) is
    // removed by LLVM afterwards, so this only ever keeps real struct fields
    // alive.
    for (size_t I = 0; I < Blk.Ops.size(); ++I) {
      if (Blk.Ops[I].Opcode != NdOp::RETURN)
        continue;
      auto seedReg = [&](uint64_t RegOff) {
        const MedVar *Last = nullptr, *Widest = nullptr;
        for (int J = static_cast<int>(I) - 1; J >= 0; --J) {
          auto &Prev = Blk.Ops[J];
          if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size > 0 &&
              Prev.Output.RegOff == RegOff) {
            if (!Last)
              Last = &Prev.Output;
            if (!Widest || Prev.Output.Size > Widest->Size)
              Widest = &Prev.Output;
          }
        }
        if (Last)
          MarkLive(*Last);
        if (Widest)
          MarkLive(*Widest);
      };
      for (uint64_t R : TRI.FPReturnRegs)
        if (RegOffVars.contains(R))
          seedReg(R);
      for (uint64_t R : TRI.IntReturnRegs)
        seedReg(R);
    }

    // What a predecessor leaves in a return register comes back from here
    // too, unless every way on from there writes all of it first: `movss
    // xmm0, [rdi]; ucomiss xmm0, xmm1; je` may skip an `addss xmm0, xmm2;
    // ret` and return what it loaded.  Each register counts on its own:
    // `movs r0, #5; movs r1, #6; ...; bxne lr` returns the five, and no ARM
    // return names it.
    const auto ReplacedAfter = [&](const MedBlock &Pred, const MedVar &V) {
      llvm::SmallVector<const MedBlock *, 8> Open{&Pred};
      llvm::SmallDenseSet<int, 8> Seen;
      while (!Open.empty()) {
        const MedBlock &From = *Open.pop_back_val();
        if (!From.ExceptionalSuccs.empty())
          return false;
        for (int Id : From.Succs) {
          if (!Seen.insert(Id).second)
            continue;
          if (Id < 0 || Id >= static_cast<int>(Func.Blocks.size()) ||
              Seen.size() > limits::ir::kMaxReturnedValueWalkBlocks)
            return false;
          const MedBlock &Next = Func.Blocks[Id];
          const auto End = llvm::find_if(Next.Ops, [&](const MedOp &Op) {
            return Op.Opcode == NdOp::RETURN || Replaces(Op, V);
          });
          if (End == Next.Ops.end())
            Open.push_back(&Next);
          else if (End->Opcode == NdOp::RETURN)
            return false;
        }
      }
      return true;
    };
    for (int PredId : Blk.Preds) {
      if (PredId < 0 || PredId >= static_cast<int>(Func.Blocks.size()))
        continue;
      auto &Pred = Func.Blocks[PredId];
      struct Writes {
        const MedVar *Last = nullptr, *Widest = nullptr;
      };
      llvm::SmallDenseMap<uint64_t, Writes, 4> Registers;
      for (auto Rit = Pred.Ops.rbegin(); Rit != Pred.Ops.rend(); ++Rit) {
        const MedVar &Out = Rit->Output;
        if (Out.Kind != MedVar::Reg || Out.Size == 0 ||
            !TRI.isReturnReg(Out.RegOff))
          continue;
        Writes &Known = Registers[Out.RegOff];
        if (!Known.Last)
          Known.Last = &Out;
        if (!Known.Widest || Out.Size > Known.Widest->Size)
          Known.Widest = &Out;
      }
      for (const auto &[Register, Known] : Registers)
        for (const MedVar *Written : {Known.Last, Known.Widest})
          if (!ReplacedAfter(Pred, *Written))
            MarkLive(*Written);
    }
  }

  // Seed: parameter register assignments before CALL/INDIR_CALL/tail-call.
  // A direct call of a function of the image may also take its arguments in
  // the convention's alternate register order (GCC's i386 regparm EAX, EDX,
  // ECX); an import never does.
  const CallArgumentConvention *Convention =
      callArgumentConvention(TargetArch, TargetFormat);
  const llvm::ArrayRef<uint64_t> AlternateArgumentRegisters =
      Convention ? Convention->AlternateRegisterOrder
                 : llvm::ArrayRef<uint64_t>();
  const llvm::ArrayRef<uint64_t> NonstandardArgumentRegisters =
      TargetArch == Arch::X86
          ? med_calling_conv_detail::i386NonstandardArgumentRegisters()
          : llvm::ArrayRef<uint64_t>();
  // A register that carries an argument can occupy only part of a
  // vector register. In particular, the odd AArch32 S registers are
  // valid VFP argument lanes between consecutive D register bases.
  const auto MayPassArgument = [&](uint64_t RegOff) {
    return TRI.isParamReg(RegOff) || TRI.isVectorReg(RegOff) ||
           TRI.isFPArgReg(RegOff, TargetFormat);
  };
  // The walks below go backward from calls, intrinsics and returns, and
  // neighboring walks pass the same ops.  Record once for each op, by its
  // block's position and its own, what those walks ask of it.  No op changes
  // until every walk is done.
  std::vector<size_t> FirstOp;
  FirstOp.reserve(Func.Blocks.size());
  size_t NumOps = 0;
  for (const MedBlock &Block : Func.Blocks) {
    FirstOp.push_back(NumOps);
    NumOps += Block.Ops.size();
  }
  auto opIndex = [&](const MedBlock &Block, int Index) {
    return FirstOp[static_cast<size_t>(&Block - Func.Blocks.data())] +
           static_cast<size_t>(Index);
  };
  enum : uint8_t {
    SetupEndKnown = 1,
    EndsSetup = 2,
    // A parameter-write walk has passed the op, or one for a direct call.
    ParamWritesWalked = 4,
    DirectParamWritesWalked = 8,
  };
  std::vector<uint8_t> OpFacts(NumOps);
  auto endsSetup = [&](const MedBlock &Block, int Index) {
    uint8_t &Facts = OpFacts[opIndex(Block, Index)];
    if (!(Facts & SetupEndKnown))
      Facts |= SetupEndKnown |
               (endsCallArgumentSetup(Block.Ops[static_cast<size_t>(Index)],
                                      /*RegistersOnly=*/true)
                    ? EndsSetup
                    : 0);
    return (Facts & EndsSetup) != 0;
  };
  // A walk ends where call setup does, or at an op that an earlier walk
  // keeping at least its registers passed: that walk went on to the same end.
  // A walk for a direct call keeps more registers than the others.  A write
  // a later one in the walk covers is none the call reads: Go's `bsr rsi,
  // rax; mov r8, -1; cmove rsi, r8` before a call left the first selection,
  // which reads what an earlier call left in RSI, and that read became a
  // fifth result of the earlier call.
  llvm::SmallDenseMap<uint64_t, uint16_t, 8> Covered;
  auto seedParamWrites = [&](const MedBlock &Block, int Before,
                             bool DirectCall) {
    const uint8_t Walked =
        DirectCall ? DirectParamWritesWalked : ParamWritesWalked;
    Covered.clear();
    for (int J = Before; J >= 0; --J) {
      uint8_t &Facts = OpFacts[opIndex(Block, J)];
      if (Facts & Walked)
        break;
      if (endsSetup(Block, J)) {
        if (!DirectCall || TargetArch != Arch::X86)
          break;
        const auto Effect = i386SetupEffect(Block.Ops[J]);
        if (Effect == I386Setup::Barrier ||
            (!LinuxCalls && Effect == I386Setup::String))
          break;
        if (Effect == I386Setup::String)
          Covered[x86reg::RCX] = 4;
      }
      Facts |= ParamWritesWalked | (DirectCall ? DirectParamWritesWalked : 0);
      const MedOp &Prev = Block.Ops[static_cast<size_t>(J)];
      if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size > 0 &&
          (MayPassArgument(Prev.Output.RegOff) ||
           (DirectCall && (llvm::is_contained(AlternateArgumentRegisters,
                                              Prev.Output.RegOff) ||
                           llvm::is_contained(NonstandardArgumentRegisters,
                                              Prev.Output.RegOff))))) {
        uint16_t &Later = Covered[Prev.Output.RegOff];
        if (Later < Prev.Output.Size)
          MarkLive(Prev.Output);
        Later = std::max(Later, Prev.Output.Size);
      }
    }
  };
  // Widen block IDs so every int value stays distinct from the hash sentinels.
  llvm::SmallDenseMap<int64_t, const MedBlock *> Blocks;
  bool UniqueBlockIds = true;
  for (const auto &Block : Func.Blocks)
    if (!Blocks.try_emplace(Block.Id, &Block).second)
      UniqueBlockIds = false;
  auto blockById = [&](int Id) -> const MedBlock * {
    const auto It = Blocks.find(Id);
    return It == Blocks.end() ? nullptr : It->second;
  };
  // Queries only add live definitions, and the graph stays unchanged until
  // every query finishes. Share completed walks across calls and returns.
  // Duplicate block IDs retain the original query-local visitation: a root
  // may differ from the first block that a predecessor ID names.
  // Each call/return prefix is queried once per register. Only predecessor
  // block ends recur, so the shared set needs no record for each call site.
  llvm::DenseSet<std::pair<const MedBlock *, uint64_t>> ReachedEnds;
  llvm::DenseSet<std::pair<const MedBlock *, uint64_t>> ReachedArgumentEnds;
  llvm::SmallVector<std::pair<const MedBlock *, int>> ReachingWorklist;
  // The ops each register's walks have passed, separately for the walks that
  // stop where call setup ends.  A walk that reaches one of them stops too:
  // the walk that passed it kept everything found from there.  With duplicate
  // block IDs each query keeps its own visits, so nothing is recorded.
  std::map<std::pair<uint64_t, bool>, std::vector<bool>> ReachingWalks;
  // Keep the definition of register \p RegOff that reaches the point after
  // op \p Before of \p Start on every incoming path: the newest write there,
  // else the register's PHI, else what reaches the end of each predecessor.
  auto seedReachingDef = [&](const MedBlock &Start, int Before, uint64_t RegOff,
                             bool Argument = false) {
    auto &Completed = Argument ? ReachedArgumentEnds : ReachedEnds;
    std::vector<bool> *Walked =
        UniqueBlockIds ? &ReachingWalks.try_emplace({RegOff, Argument}, NumOps)
                              .first->second
                       : nullptr;
    ReachingWorklist.push_back({&Start, Before});
    std::set<std::pair<int, int>> Visited;
    while (!ReachingWorklist.empty()) {
      const auto [Block, Last] = ReachingWorklist.back();
      ReachingWorklist.pop_back();
      if (UniqueBlockIds) {
        if (Last == static_cast<int>(Block->Ops.size()) - 1 &&
            !Completed.insert({Block, RegOff}).second)
          continue;
      } else if (!Visited.insert({Block->Id, Last}).second) {
        continue;
      }
      bool Found = false;
      for (int J = Last; J >= 0; --J) {
        if (Walked) {
          const size_t Index = opIndex(*Block, J);
          if ((*Walked)[Index]) {
            Found = true;
            break;
          }
          (*Walked)[Index] = true;
        }
        const MedOp &Op = Block->Ops[static_cast<size_t>(J)];
        const MedVar &Output = Op.Output;
        if (Argument && endsSetup(*Block, J)) {
          // The preceding call's explicit result can be passed on, but
          // setup before a call or opaque intrinsic is no later argument.
          if (Output.Kind == MedVar::Reg && Output.Size &&
              Output.RegOff == RegOff)
            MarkLive(Output);
          Found = true;
          break;
        }
        if (Output.Kind != MedVar::Reg || Output.Size == 0 ||
            Output.RegOff != RegOff)
          continue;
        MarkLive(Output);
        Found = true;
        break;
      }
      if (Found)
        continue;
      for (const PhiNode &Phi : Block->Phis)
        if (Phi.Output.Kind == MedVar::Reg && Phi.Output.Size > 0 &&
            Phi.Output.RegOff == RegOff) {
          MarkLive(Phi.Output);
          Found = true;
        }
      if (Found)
        continue;
      for (int PredId : Block->Preds)
        if (const MedBlock *Pred = blockById(PredId))
          ReachingWorklist.push_back(
              {Pred, static_cast<int>(Pred->Ops.size()) - 1});
    }
  };
  // A call reads SP to locate outgoing stack arguments, but its implicit input
  // is added only by later ABI recovery.  Keep the reaching definition on every
  // incoming path, including a final POP or an adjustment in a predecessor
  // block; otherwise the call frame can shift after DCE.  Returns read it too.
  auto seedReachingStackPointer = [&](const MedBlock &Start, int Before) {
    if (HasStackPointerPhi || !StackWrites.empty())
      seedReachingDef(Start, Before, TRI.StackPointer);
  };
  // A second FP store can publish the signed frame record. Its projection
  // checks that FP and preserved registers used to hold LR for profiling
  // are restored on every exit. RETURN itself may name only LR.
  auto seedPublishedFrame = [&](const MedBlock &Start, int Before) {
    if (FramePointerStores < 2)
      return;
    seedReachingDef(Start, Before, TRI.FramePointer);
    for (uint64_t Register : LinkCopies)
      seedReachingDef(Start, Before, Register);
  };
  // Go's internal ABI returns integer results in RAX, RBX, RCX, RDI, RSI and
  // R8-R11 (goIntegerArgumentRegisters).  Which of them a function returns,
  // only its callers tell, after this pass (materializeGoCallResults): keep
  // the definition of each that reaches a return, so a result its callers
  // read keeps its value, found as the return lowers it (goReturnedValue):
  // the newest write of the whole register, or its PHI.  Every write of the
  // register defines the whole of it too; a narrower value is one of its
  // own, which a later write of the whole register leaves stale.  A call
  // that clobbers the register before the return leaves the call's result
  // there, which no op defines.
  if ((TargetArch == Arch::X64 || TargetArch == Arch::AArch64) && Image &&
      Image->ExceptionMetadata.GoModule &&
      Image->ExceptionMetadata.GoModule->RegisterArguments &&
      isGoCode(*Image, Func.Entry)) {
    llvm::SmallVector<std::pair<const MedBlock *, int>, 8> Work;
    llvm::SmallDenseSet<const MedBlock *, 8> Ended;
    for (const uint64_t Register :
         goIntegerArgumentRegisters(TargetArch).drop_front()) {
      Ended.clear();
      for (const MedBlock &Blk : Func.Blocks)
        if (!Blk.Ops.empty() && Blk.Ops.back().Opcode == NdOp::RETURN)
          Work.push_back({&Blk, static_cast<int>(Blk.Ops.size()) - 2});
      while (!Work.empty()) {
        const auto [Block, Last] = Work.pop_back_val();
        if (Last == static_cast<int>(Block->Ops.size()) - 1 &&
            !Ended.insert(Block).second)
          continue;
        bool Ends = false;
        for (int J = Last; J >= 0 && !Ends; --J) {
          const MedOp &Op = Block->Ops[static_cast<size_t>(J)];
          if (Op.Output.Kind == MedVar::Reg &&
              Op.Output.Size == TRI.FullRegWidth &&
              Op.Output.RegOff == Register) {
            MarkLive(Op.Output);
            Ends = true;
          } else if ((Op.Opcode == NdOp::CALL ||
                      Op.Opcode == NdOp::INDIR_CALL) &&
                     !Op.PreservesCallerSaved &&
                     !callPreservesRegisterBytes(TargetArch,
                                                 Op.CallPreservedGPRs, Register,
                                                 TRI.FullRegWidth)) {
            Ends = true;
          }
        }
        if (Ends)
          continue;
        if (const PhiNode *Phi = aggregateReturnPhi(*Block, Register);
            Phi && Phi->Output.Size == TRI.FullRegWidth) {
          MarkLive(Phi->Output);
          continue;
        }
        for (const int PredId : Block->Preds)
          if (const MedBlock *Pred = blockById(PredId))
            Work.push_back({Pred, static_cast<int>(Pred->Ops.size()) - 1});
      }
    }
  }
  bool KeepUnresolvedRegisterSetup = false;
  for (auto &Blk : Func.Blocks) {
    bool HasCall = false;
    for (size_t I = 0; I < Blk.Ops.size(); ++I) {
      bool IsCall = (Blk.Ops[I].Opcode == NdOp::CALL ||
                     Blk.Ops[I].Opcode == NdOp::INDIR_CALL ||
                     (Blk.Ops[I].Opcode == NdOp::INTRINSIC &&
                      !mipsScalarMedShapeIsValid(Blk.Ops[I], TargetArch)));
      bool IsTail = (Blk.Ops[I].Opcode == NdOp::INDIR_BR && Blk.Succs.empty());
      if (!IsCall && !IsTail)
        continue;
      seedReachingStackPointer(Blk, static_cast<int>(I) - 1);
      const MedOp &Call = Blk.Ops[I];
      if (IsTail || Call.IsTailCall)
        seedPublishedFrame(Blk, static_cast<int>(I) - 1);
      // A dedicated result-buffer register is an implicit call input too.
      // ABI recovery runs later: deleting AArch64's X8 setup here severs
      // aggregate results whenever constant folding triggers register DCE.
      if (TRI.indirectResultReg() &&
          (Call.Opcode == NdOp::CALL || Call.Opcode == NdOp::INDIR_CALL ||
           IsTail))
        seedReachingDef(Blk, static_cast<int>(I) - 1, TRI.indirectResultReg());
      // A complete fixed FP signature already names every argument, including
      // outgoing stack loads. Scratch vector writes are not implicit inputs.
      if (Call.ScalarCallSignature &&
          boundFloatingCallArguments(Call, TargetArch, TargetFormat)) {
        HasCall = true;
        continue;
      }
      const bool DirectCall =
          Call.Opcode == NdOp::CALL && Call.NumInputs >= 1 &&
          Call.Inputs[0].isConst() &&
          !(Image && Image->findImportAt(Call.Inputs[0].ConstVal));
      // A direct jump into a split kernel continuation can pass this
      // frame as an implicit input. Its load proof is not available until
      // ABI recovery. Keep the actual reaching EBP definition, not a
      // fabricated live-in for the caller.
      if (DirectCall && Call.IsTailCall && TargetArch == Arch::X86 &&
          TargetFormat == BinaryFormat::ELF && Image &&
          isLinuxKernelTypeImage(*Image))
        seedReachingDef(Blk, static_cast<int>(I) - 1, TRI.FramePointer);
      if (DirectCall && !NonstandardArgumentRegisters.empty()) {
        const auto Reads =
            CallEntryReadGPRs ? CallEntryReadGPRs->find(Call.Inputs[0].ConstVal)
                              : std::map<va_t, GPRReadWidths>::const_iterator{};
        if (CallEntryReadGPRs && Reads != CallEntryReadGPRs->end()) {
          // A summarized read may reach across several empty blocks or a
          // join. Keep its actual reaching definitions before ABI recovery
          // has named the call's arguments.
          for (uint64_t Register : NonstandardArgumentRegisters)
            if (Reads->second[Register / 8])
              seedReachingDef(Blk, static_cast<int>(I) - 1, Register);
        } else {
          KeepUnresolvedRegisterSetup = true;
        }
      }
      // Converting a retpoline into an indirect call must not erase
      // the EAX setup before ABI recovery can check a frame argument.
      // Retain the local writes, not speculative live-ins.
      const bool DispatchSetup =
          LinuxCalls && TargetArch == Arch::X86 && Image &&
          Call.Opcode == NdOp::INDIR_CALL && !Call.IsTailCall &&
          Call.NumInputs == 1 && !Call.Inputs[0].isConst() &&
          Func.CallInfos.empty() && x86LinuxDispatchRegister(*Image, Call);
      seedParamWrites(Blk, static_cast<int>(I) - 1,
                      DirectCall || DispatchSetup);
      // An indirect call into Go code by the internal ABI takes its arguments
      // in Go's registers, which the platform's need not name: RAX and RBX
      // are neither System V's nor Win64's (goIndirectCallTakesGoRegisters).
      if (Image && Call.Opcode == NdOp::INDIR_CALL &&
          goIndirectCallTakesGoRegisters(*Image, Func, Blk, I))
        for (const uint64_t Register : goIntegerArgumentRegisters(TargetArch))
          seedReachingDef(Blk, static_cast<int>(I) - 1, Register,
                          /*Argument=*/true);
      // So does a direct call of code Go compiled where a call takes its
      // arguments from the setup its caller writes, with no summary to bind
      // them (arm64): X9 to X15 carry Go's tenth to sixteenth argument and
      // nothing the platform passes.
      if (Image && DirectCall && Convention &&
          Convention->ArgumentsFromCallSetup &&
          usesGoRegisterArguments(*Image, Call.Inputs[0].ConstVal))
        for (const uint64_t Register : goIntegerArgumentRegisters(TargetArch))
          seedReachingDef(Blk, static_cast<int>(I) - 1, Register,
                          /*Argument=*/true);
      // Setup can dominate several branches before the call. Keeping only
      // its immediate predecessor silently deletes these implicit inputs
      // before ABI recovery has bound them. Reuse the per-register walk,
      // stopping at each earlier call; its shared block-end cache bounds
      // repeated queries to one visit per register and block.
      if (Call.Opcode == NdOp::CALL || Call.Opcode == NdOp::INDIR_CALL ||
          IsTail)
        for (const auto &[Register, Ids] : RegOffVars)
          if (MayPassArgument(Register) ||
              (DirectCall &&
               llvm::is_contained(AlternateArgumentRegisters, Register)))
            seedReachingDef(Blk, static_cast<int>(I) - 1, Register,
                            /*Argument=*/true);
      // IP-map / EH splits often isolate the CALL. `lea r8; mov edx; lea rcx`
      // then sit in the predecessor and must stay live as call setup.  A
      // conditional choice between two calls does the same: each arm may add
      // `mov edx, eax` before its call while the shared `lea ecx` stays in
      // the dominating block.  Unless another call precedes this one in its
      // block, the predecessors' trailing parameter writes are its setup.
      if (HasCall)
        continue;
      HasCall = IsCall;
      for (int PredId : Blk.Preds)
        if (const MedBlock *Pred = blockById(PredId))
          seedParamWrites(*Pred, static_cast<int>(Pred->Ops.size()) - 1,
                          DirectCall);
    }
  }

  // An incomplete callee summary is no proof that a private argument
  // register is unread. Retain its definitions in one bounded pass rather
  // than walking the entire predecessor graph afresh for each unknown call.
  // Keeping setup does not publish a parameter or a calling convention.
  if (KeepUnresolvedRegisterSetup)
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
            llvm::is_contained(NonstandardArgumentRegisters, Op.Output.RegOff))
          MarkLive(Op.Output);

  // A return reads state that its operands do not name.  It pops its target
  // through the stack pointer and hands the restored stack pointer back to the
  // caller, and return typing proves a trailing `pop eax` a register restore
  // by that stack advance.  An x87 floating-point return is logical st0, whose
  // physical slot depends on TOP at the return; return typing and the RETURN
  // emitter read the newest x87 write that reaches it, so keep the reaching
  // definition of every slot.  LLVM drops the slots the typed return ignores.
  std::vector<uint64_t> X87ReturnSlots;
  for (const auto &Entry : RegOffVars)
    if (TRI.isX87ReturnReg(Entry.first))
      X87ReturnSlots.push_back(Entry.first);
  for (const MedBlock &Blk : Func.Blocks)
    for (size_t I = 0; I < Blk.Ops.size(); ++I) {
      if (Blk.Ops[I].Opcode != NdOp::RETURN)
        continue;
      const int Before = static_cast<int>(I) - 1;
      seedReachingStackPointer(Blk, Before);
      seedPublishedFrame(Blk, Before);
      for (uint64_t Slot : X87ReturnSlots)
        seedReachingDef(Blk, Before, Slot);
      // A shared return thunk can sit in a block of its own. Its
      // predecessors may write the two words in either order, and the
      // RETURN operand names only the first. Keep the reaching second
      // word for the later callee proof, not just the last return write
      // across all register families. This does not declare a pair.
      if (!Blk.Preds.empty() &&
          (TargetArch == Arch::X64 || TargetArch == Arch::X86))
        if (const auto Second = secondIntegerResultRegister(TRI);
            Second && RegOffVars.contains(Second))
          seedReachingDef(Blk, Before, Second);
      // What a return hands back is the newest write of its integer return
      // register on every path to it, however far up: AArch64's `mov w0,
      // wzr; b f` sets a filter's result before the tail-called body's
      // branches.  Where the return's block, its PHIs and its predecessors
      // write none, the seeding above keeps nothing of it.
      const auto WritesReturn = [&](const MedBlock &Block, size_t End) {
        for (size_t J = 0; J < End; ++J)
          if (Block.Ops[J].Output.Kind == MedVar::Reg &&
              Block.Ops[J].Output.Size > 0 &&
              Block.Ops[J].Output.RegOff == TRI.IntReturnReg)
            return true;
        return false;
      };
      bool Seeded = WritesReturn(Blk, I) ||
                    llvm::any_of(Blk.Phis, [&](const PhiNode &Phi) {
                      return Phi.Output.Kind == MedVar::Reg &&
                             Phi.Output.Size > 0 &&
                             Phi.Output.RegOff == TRI.IntReturnReg;
                    });
      for (int PredId : Blk.Preds)
        if (!Seeded)
          if (const MedBlock *Pred = blockById(PredId))
            Seeded = WritesReturn(*Pred, Pred->Ops.size());
      if (!Seeded)
        seedReachingDef(Blk, Before, TRI.IntReturnReg);
    }

  // A stack-pointer write whose value is the stack pointer less a runtime byte
  // count commits a dynamic allocation (`sub esp,eax`, or i386 `sub esi,edx;
  // mov esp,esi`).  From then on the memory between the new and the old stack
  // pointer belongs to this frame, even when nothing reads the stack pointer
  // again because the epilogue restores it from the frame pointer.  The
  // emitter lowers such a write to an alloca, so keep it and its size live.
  llvm::DenseMap<std::pair<int, int>, const MedOp *, DCEValueKeyInfo> ValueDefs;
  llvm::DenseMap<std::pair<int, int>, const PhiNode *, DCEValueKeyInfo>
      ValuePhis;
  if (!StackWrites.empty())
    for (const MedBlock &Blk : Func.Blocks) {
      for (const PhiNode &Phi : Blk.Phis)
        if (Phi.Output.Id >= 0)
          ValuePhis.try_emplace(
              std::make_pair(Phi.Output.Id, Phi.Output.SSAVer), &Phi);
      for (const MedOp &Op : Blk.Ops)
        if (Op.Output.Id >= 0 &&
            !(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
              Op.Inputs[0].Id == Op.Output.Id &&
              Op.Inputs[0].SSAVer == Op.Output.SSAVer))
          ValueDefs.try_emplace(std::make_pair(Op.Output.Id, Op.Output.SSAVer),
                                &Op);
    }
  auto defOf = [&](const MedVar &V) -> const MedOp * {
    if (V.Id < 0)
      return nullptr;
    const auto It = ValueDefs.find({V.Id, V.SSAVer});
    return It == ValueDefs.end() ? nullptr : It->second;
  };
  auto isStackPointerDerived = [&](const MedVar &Start) {
    std::vector<std::pair<MedVar, int>> Pending{{Start, 0}};
    std::set<std::pair<int, int>> Visited;
    while (!Pending.empty()) {
      const auto [V, Depth] = Pending.back();
      Pending.pop_back();
      if (V.isConst() || V.Id < 0 || Depth > limits::kMaxStackPtrTraceDepth ||
          !Visited.insert({V.Id, V.SSAVer}).second)
        continue;
      if (V.Kind == MedVar::Reg && TRI.isStackPointer(V.RegOff))
        return true;
      if (const auto Phi = ValuePhis.find({V.Id, V.SSAVer});
          Phi != ValuePhis.end()) {
        for (const auto &[PredId, Arg] : Phi->second->Args)
          Pending.push_back({Arg, Depth + 1});
        continue;
      }
      const MedOp *Def = defOf(V);
      if (!Def || Def->NumInputs < 1)
        continue;
      switch (Def->Opcode) {
      case NdOp::COPY:
      case NdOp::SUBBYTES:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::INT_AND:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
        Pending.push_back({Def->Inputs[0], Depth + 1});
        break;
      default:
        break;
      }
    }
    return false;
  };
  auto commitsRuntimeAllocation = [&](const MedOp &Write) {
    const MedOp *Def = &Write;
    for (int Depth = 0; Depth <= limits::kMaxStackPtrTraceDepth; ++Depth) {
      if (Def->Opcode == NdOp::INT_SUB && Def->NumInputs == 2)
        return !Def->Inputs[1].isConst() &&
               isStackPointerDerived(Def->Inputs[0]) &&
               !isStackPointerDerived(Def->Inputs[1]);
      const bool Transport =
          Def->NumInputs >= 1 &&
          (Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT ||
           (Def->Opcode == NdOp::SUBBYTES && Def->NumInputs == 2 &&
            Def->Inputs[1].isConst() && Def->Inputs[1].ConstVal == 0));
      if (!Transport)
        return false;
      Def = defOf(Def->Inputs[0]);
      if (!Def)
        return false;
    }
    return false;
  };
  for (const MedOp *Write : StackWrites)
    if (commitsRuntimeAllocation(*Write))
      MarkLive(Write->Output);

  auto isFlagVar = [&](const MedVar &V) {
    if (V.Kind == MedVar::Flag)
      return true;
    if (V.Kind != MedVar::Reg)
      return false;
    if (TRI.isFlag(V.RegOff, V.Size ? V.Size : 1))
      return true;
    return V.RegOff == TRI.FlagCF || V.RegOff == TRI.FlagZF ||
           V.RegOff == TRI.FlagNF || V.RegOff == TRI.FlagVF ||
           (TRI.FlagPF != 0 && V.RegOff == TRI.FlagPF) ||
           (TRI.FlagDF != 0 && V.RegOff == TRI.FlagDF);
  };

  // Seed PHIs that can be implicit ABI live-ins (call args, returns,
  // callee-saves, SP/FP).  Flag and temp PHIs stay live only when a later
  // essential op reads them; otherwise CMP/TEST leftover PF popcount and
  // flag SSA survive at joins (cookie / seh_probe LLVM-to-C).
  for (auto &Blk : Func.Blocks) {
    for (auto &Phi : Blk.Phis) {
      const MedVar &V = Phi.Output;
      if (isFlagVar(V) || V.Kind != MedVar::Reg)
        continue;
      if (!(MayPassArgument(V.RegOff) || TRI.isReturnReg(V.RegOff) ||
            TRI.isCalleeSaveReg(V.RegOff) || TRI.isStackPointer(V.RegOff) ||
            TRI.isFramePointer(V.RegOff) || TRI.isLinkRegister(V.RegOff)))
        continue;
      MarkLive(V);
      for (auto &[PredId, Arg] : Phi.Args)
        MarkLive(Arg);
    }
  }

  // A partial register clobber is also an implicit use of its pre-call value:
  // AAPCS64 preserves the low 64 bits of v8-v15 even when their upper half is
  // overwritten.  Keep that hidden input's def-use chain alive.
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (Clobber.PreservedPrefixSize > 0)
      MarkLive(Clobber.PreservedInput);

  // Propagate liveness with a worklist over definitions: a live value makes
  // its defining operation (or PHI) live, which makes their inputs live.
  // These bounded leaves never use arithmetic flags to select memory or
  // control effects. Their explicit old flags affect only the returned flags
  // on normal completion. Keeping that dependency conditional prevents a dead
  // flags result from creating an undefined entry flag or source parameter.
  const auto FlagResult = [](const MedOp &Op) -> const MedVar * {
    if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
        !Op.Inputs[0].isConst())
      return nullptr;
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
    if (!isX86BoundedLeafIntrinsic(Id) ||
        !x86BoundedLeafShapeIsValid(Id, x86BoundedLeafMedShape(Op)))
      return nullptr;
    return &Op.IntrinsicOutputs.back();
  };
  llvm::DenseMap<std::pair<int, int>, llvm::SmallVector<MedOp *, 1>,
                 DCEValueKeyInfo>
      OpDefs;
  llvm::DenseMap<std::pair<int, int>, llvm::SmallVector<PhiNode *, 1>,
                 DCEValueKeyInfo>
      PhiDefs;
  // A callee that never writes the integer return register, but leaves a
  // float, keeps its output until the recovery of results has read it. What
  // reads that output then reads the caller's own value again
  // (keepCallersValueInReturnRegister), so its definition stays as well.
  llvm::SmallDenseMap<const MedOp *, std::pair<const MedBlock *, int>, 4>
      KeptAcross;
  for (auto &Blk : Func.Blocks) {
    for (auto &Phi : Blk.Phis)
      if (Phi.Output.Id >= 0)
        PhiDefs[{Phi.Output.Id, Phi.Output.SSAVer}].push_back(&Phi);
    for (auto &Op : Blk.Ops) {
      if (Op.Output.Id >= 0)
        OpDefs[{Op.Output.Id, Op.Output.SSAVer}].push_back(&Op);
      if (TargetArch == Arch::X64 && Op.CallPreservedGPRs &&
          Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == TRI.IntReturnReg &&
          callPreservesRegisterBytes(TargetArch, Op.CallPreservedGPRs,
                                     Op.Output.RegOff, Op.Output.Size))
        KeptAcross[&Op] = {&Blk, static_cast<int>(&Op - Blk.Ops.data())};
      if (const auto *Flags = FlagResult(Op))
        OpDefs[{Flags->Id, Flags->SSAVer}].push_back(&Op);
    }
  }
  auto markInputs = [&](const MedOp &Op) {
    const bool UnusedMerge =
        mipsScalarMedShapeIsValid(Op, TargetArch) &&
        mips::mergeLoad(static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) &&
        !LiveDefs.count({Op.Output.Id, Op.Output.SSAVer});
    for (uint8_t I = 0; I < Op.NumInputs; ++I) {
      // The previous destination contributes only to the returned value;
      // the effective address alone selects all reads and faults.
      if (I == 2 && UnusedMerge)
        continue;
      if (I == X86BoundedLeafFlagOperand)
        if (const auto *Flags = FlagResult(Op);
            Flags && !LiveDefs.count({Flags->Id, Flags->SSAVer}))
          continue;
      if (Op.Inputs[I].Id >= 0) {
        auto Key = std::make_pair(Op.Inputs[I].Id, Op.Inputs[I].SSAVer);
        if (LiveDefs.insert(Key).second)
          Worklist.push_back(Key);
      }
    }
  };
  if (Image && Image->ARMGameBoyAdvance && !Func.SkippedSSA)
    for (auto &Blk : Func.Blocks)
      for (auto &Op : Blk.Ops) {
        const bool Load = Op.Opcode == NdOp::LOAD && Op.NumInputs == 1;
        if ((!Load && !(Op.Opcode == NdOp::STORE && Op.NumInputs == 2)) ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.SourceObserved)
          continue;
        const auto At = deviceAddress(*Image, Op.Inputs[0], OpDefs, PhiDefs,
                                      limits::ir::kMedDeviceAddressDepth);
        if (At && Image->mayAccessDeviceMemory(*At, Load ? Op.Output.Size
                                                         : Op.Inputs[1].Size))
          Op.SourceObserved = true;
      }
  for (auto &Blk : Func.Blocks)
    for (auto &Op : Blk.Ops)
      if (isEssential(Op)) {
        if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 6 &&
            Op.Inputs[0].isConst() && SourceReturnProjectionEnabled &&
            !Func.SkippedSSA && UniqueBlockIds &&
            (TargetArch == Arch::X86 || TargetArch == Arch::X64))
          trimRepStatus(Func, Blk, Op, TargetArch, OpDefs, blockById);
        markInputs(Op);
      }
  const auto Propagate = [&] {
    while (!Worklist.empty()) {
      const auto Key = Worklist.back();
      Worklist.pop_back();
      if (auto It = PhiDefs.find(Key); It != PhiDefs.end())
        for (PhiNode *Phi : It->second)
          for (auto &[PredId, Arg] : Phi->Args)
            if (Arg.Id >= 0) {
              auto ArgKey = std::make_pair(Arg.Id, Arg.SSAVer);
              if (LiveDefs.insert(ArgKey).second)
                Worklist.push_back(ArgKey);
            }
      if (auto It = OpDefs.find(Key); It != OpDefs.end())
        for (MedOp *Op : It->second) {
          markInputs(*Op);
          if (const auto Call = KeptAcross.find(Op); Call != KeptAcross.end())
            seedReachingDef(*Call->second.first, Call->second.second - 1,
                            Op->Output.RegOff);
        }
    }
  };
  Propagate();
  // A load nobody reads stays for its fault. What its address comes from has
  // a reader then, so the later of two such loads goes first.
  if (ProbingLoads Probes(Func, Image, TargetArch, TargetFormat);
      Probes.possible())
    for (MedBlock &Blk : llvm::reverse(Func.Blocks))
      for (size_t I = Blk.Ops.size(); I-- > 0;) {
        MedOp &Op = Blk.Ops[I];
        if (Op.Opcode != NdOp::LOAD || isEssential(Op) ||
            LiveDefs.count({Op.Output.Id, Op.Output.SSAVer}) ||
            !Probes.mayFault(Blk, I))
          continue;
        Op.SourceObserved = true;
        markInputs(Op);
        Propagate();
      }
  for (auto &Blk : Func.Blocks) {
    bool EntryCopies = &Blk == &Func.Blocks.front();
    for (auto &Op : Blk.Ops) {
      EntryCopies &= Op.Opcode == NdOp::COPY;
      if (const auto *Flags = FlagResult(Op);
          Flags && !LiveDefs.count({Flags->Id, Flags->SSAVer}))
        Op.Inputs[X86BoundedLeafFlagOperand] = MedVar::makeConst(
            0, X86ArithmeticFlagsBytes, ConstantAddressProvenance::Scalar);
      const bool OutputLive =
          Op.Output.Id >= 0 && LiveDefs.count({Op.Output.Id, Op.Output.SSAVer});
      if (!OutputLive && mipsScalarMedShapeIsValid(Op, TargetArch) &&
          mips::mergeLoad(static_cast<Intrinsic>(Op.Inputs[0].ConstVal)))
        Op.Inputs[2] = MedVar::makeConst(0, Op.Inputs[2].Size,
                                         ConstantAddressProvenance::Scalar);
      // Multi-root SSA can number an entry copy after version zero. Copy
      // propagation then leaves readers of its incoming operand while the
      // copy's result is unused. Retain the live-in declaration: stack and
      // callee-save proofs still need its entry provenance.
      const bool IncomingLive =
          EntryCopies && Op.NumInputs == 1 && Op.Output.Kind == MedVar::Reg &&
          Op.Output.Size && Op.Inputs[0].Kind == MedVar::Reg &&
          Op.Inputs[0].SSAVer == 0 && Op.Output.Id == Op.Inputs[0].Id &&
          Op.Output.RegOff == Op.Inputs[0].RegOff &&
          Op.Output.Size == Op.Inputs[0].Size &&
          Op.Output.TheArch == Op.Inputs[0].TheArch &&
          LiveDefs.count({Op.Inputs[0].Id, Op.Inputs[0].SSAVer});
      if (isEssential(Op) || OutputLive || IncomingLive)
        Op.Dead = false;
      else if (Op.Output.Id >= 0)
        Op.Dead = true;
    }
  }

  for (auto &Blk : Func.Blocks) {
    Blk.Ops.erase(std::remove_if(Blk.Ops.begin(), Blk.Ops.end(),
                                 [](const MedOp &Op) { return Op.Dead; }),
                  Blk.Ops.end());
    Blk.Phis.erase(std::remove_if(Blk.Phis.begin(), Blk.Phis.end(),
                                  [&](const PhiNode &Phi) {
                                    if (Phi.Output.Id < 0)
                                      return false;
                                    return !LiveDefs.count(
                                        {Phi.Output.Id, Phi.Output.SSAVer});
                                  }),
                   Blk.Phis.end());
  }
}

namespace {
using ValueId = std::pair<int, int>;
ValueId idOf(const MedVar &V) { return {V.Id, V.SSAVer}; }

/// The bytes the filter or termination handler \p Callback reads of its
/// parent's frame, from the frame address it is given in its second argument.
/// There is no answer where it passes the address on or indexes the frame.
std::optional<FrameByteRuns> parentFrameReads(MedFunc &Callback, Arch TheArch,
                                              BinaryFormat Format) {
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  const llvm::ArrayRef<uint64_t> Arguments =
      TRI.integerArgumentLayout(Format).Registers;
  if (TheArch != Arch::X64 || Callback.SkippedSSA || Arguments.size() < 2)
    return std::nullopt;
  // How far from the frame address each value made from it points, where one
  // constant says so.
  using Place = std::optional<int64_t>;
  std::map<ValueId, Place> Places;
  const auto PlaceOf = [&](const MedVar &V) -> const Place * {
    static constexpr Place Start = 0;
    if (V.Kind == MedVar::Reg && V.SSAVer == 0 && V.RegOff == Arguments[1])
      return &Start;
    const auto Found = Places.find(idOf(V));
    return V.Id < 0 || Found == Places.end() ? nullptr : &Found->second;
  };
  const auto Record = [&](const MedVar &V, const Place &At) {
    const auto [Known, Added] = Places.try_emplace(idOf(V), At);
    if (!Added && (!Known->second || Known->second == At))
      return false;
    if (!Added)
      Known->second.reset();
    return true;
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const MedBlock &Block : Callback.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &Incoming : Phi.Args)
          if (const Place *At = PlaceOf(Incoming.second))
            Changed |= Record(Phi.Output, *At);
      for (const MedOp &Op : Block.Ops) {
        if (Op.Output.Id < 0 || isEssential(Op) || Op.Opcode == NdOp::LOAD)
          continue;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (const Place *From = PlaceOf(Op.Inputs[I])) {
            Place At;
            if (*From && I == 0 && Op.Opcode == NdOp::COPY)
              At = *From;
            else if (*From && I == 0 && Op.NumInputs == 2 &&
                     Op.Inputs[1].isConst() &&
                     (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB))
              At = Op.Opcode == NdOp::INT_ADD
                       ? **From + int64_t(Op.Inputs[1].ConstVal)
                       : **From - int64_t(Op.Inputs[1].ConstVal);
            Changed |= Record(Op.Output, At);
          }
      }
    }
  }
  FrameByteRuns Reads;
  std::set<const MedOp *> Kept;
  for (const MedBlock &Block : Callback.Blocks)
    for (const MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const Place *At = PlaceOf(Op.Inputs[I]);
        if (!At)
          continue;
        if (Op.Opcode == NdOp::LOAD) {
          if (!*At)
            return std::nullopt;
          Reads.emplace_back(**At, **At + Op.Output.Size);
        } else if (Op.Opcode == NdOp::STORE && I == 1) {
          Kept.insert(&Op);
        } else if (isEssential(Op) && Op.Opcode != NdOp::STORE) {
          return std::nullopt;
        }
      }
  if (llvm::any_of(Callback.CallInfos, [&](const MedCallInfo &Call) {
        return llvm::any_of(Call.Args,
                            [&](const MedVar &V) { return PlaceOf(V); });
      }))
    return std::nullopt;
  // What it keeps of the address in its own frame must rest there.
  if (!Kept.empty()) {
    const auto Readers = frameStoreReaders(Callback, TheArch, Format, {});
    if (llvm::any_of(Kept, [&](const MedOp *Store) {
          const auto Own = Readers.find(Store);
          return Own == Readers.end() || !Own->second.empty();
        }))
      return std::nullopt;
  }
  return Reads;
}
} // namespace

std::map<va_t, FrameByteRuns> callbackFrameReads(std::vector<MedFunc> &Funcs,
                                                 const BinaryImage &Image) {
  std::set<va_t> Callbacks;
  for (const MedFunc &Func : Funcs)
    if (Func.ExceptionMetadata && Func.ExceptionMetadata->SEH)
      for (const SEHScopeRecord &Scope : Func.ExceptionMetadata->SEH->Scopes)
        if (Scope.Kind != SEHScopeKind::CatchAll)
          Callbacks.insert(Scope.FilterOrFinallyVA);
  std::map<va_t, FrameByteRuns> Reads;
  for (MedFunc &Func : Funcs)
    if (Callbacks.count(Func.Entry))
      if (auto Read = parentFrameReads(Func, Image.Arch, Image.abiFormat()))
        Reads.emplace(Func.Entry, std::move(*Read));
  return Reads;
}

std::optional<FrameByteRuns>
frameReadsByCallbacks(const MedFunc &Func, BinaryFormat Format,
                      const std::map<va_t, FrameByteRuns> &CallbackReads) {
  FrameByteRuns Reads;
  const auto &EH = Func.ExceptionMetadata;
  // A landing pad is code of the function itself.
  if (!EH || Format != BinaryFormat::COFF || EH->Itanium)
    return Reads;
  if (EH->Cxx)
    return std::nullopt;
  // __GSHandlerCheck only tests the stack guard.
  if (!EH->SEH)
    return EH->Personality == ExceptionPersonality::None ||
                   EH->Personality == ExceptionPersonality::GSHandlerCheck
               ? std::optional(Reads)
               : std::nullopt;
  for (const SEHScopeRecord &Scope : EH->SEH->Scopes) {
    if (Scope.Kind == SEHScopeKind::CatchAll)
      continue;
    const auto Found = CallbackReads.find(Scope.FilterOrFinallyVA);
    if (Found == CallbackReads.end())
      return std::nullopt;
    if (Found->second.empty())
      continue;
    const auto Frame =
        Func.SEHTerminationFrameBytes.find(Scope.FilterOrFinallyVA);
    if (Frame == Func.SEHTerminationFrameBytes.end())
      return std::nullopt;
    const int64_t Below = static_cast<int64_t>(Frame->second);
    for (const auto &[Begin, End] : Found->second)
      Reads.emplace_back(Begin - Below, End - Below);
  }
  return Reads;
}

bool readsInputsForEffect(const MedFunc &Func, const TargetRegInfo &TRI,
                          const MedOp &Op) {
  return isEssential(Op) &&
         (Op.Opcode != NdOp::RETURN ||
          (TRI.ReturnOperandIsValue && !Func.ReturnsNoValue));
}

bool mayReturnFloating(const MedFunc &Func) {
  return !Func.ReturnType || (Func.ReturnType->Kind != NdTypeKind::Void &&
                              Func.ReturnType->Kind != NdTypeKind::Int &&
                              Func.ReturnType->Kind != NdTypeKind::Ptr);
}

namespace {
/// Whether \p V stands in a register the function returns a floating or a
/// divided result in.
bool leavesInRegister(const MedFunc &Func, const TargetRegInfo &TRI,
                      const MedVar &V) {
  if (V.Kind != MedVar::Reg)
    return false;
  return (mayReturnFloating(Func) &&
          (TRI.isX87ReturnReg(V.RegOff) ||
           (TRI.hasFPReturnReg() && V.RegOff == TRI.FPReturnReg))) ||
         llvm::any_of(Func.MultiReturn, [&](const MedReturnReg &Field) {
           return Field.RegOff == V.RegOff;
         });
}

/// Calls \p Visit with each write of \p Register that may still stand in it
/// where \p Func returns.
void visitLastWrites(const MedFunc &Func, const TargetRegInfo &TRI,
                     uint64_t Register,
                     llvm::function_ref<void(const MedVar &)> Visit) {
  // Visits the writes that may still stand behind the first End operations of
  // a block; returns whether one replaces all of the register.
  const auto VisitNewest = [&](const MedBlock &Block, size_t End) {
    const auto Writes = [&](const MedVar &V) {
      if (V.Kind != MedVar::Reg || !V.Size || V.RegOff != Register)
        return false;
      Visit(V);
      return V.Size >= TRI.PointerSize;
    };
    while (End-- > 0)
      if (Writes(Block.Ops[End].Output))
        return true;
    bool Replaced = false;
    for (const PhiNode &Phi : Block.Phis)
      Replaced |= Writes(Phi.Output);
    return Replaced;
  };
  llvm::DenseMap<int64_t, const MedBlock *> BlockById;
  for (const MedBlock &Block : Func.Blocks)
    BlockById.try_emplace(Block.Id, &Block);
  llvm::SmallVector<const MedBlock *> Worklist;
  llvm::DenseSet<const MedBlock *> Passed;
  const auto GoBack = [&](const MedBlock &Block) {
    for (const int Id : Block.Preds)
      if (const MedBlock *Pred = BlockById.lookup(Id);
          Pred && Passed.insert(Pred).second)
        Worklist.push_back(Pred);
  };
  for (const MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      if (Block.Ops[I].Opcode == NdOp::RETURN && !VisitNewest(Block, I))
        GoBack(Block);
  while (!Worklist.empty())
    if (const MedBlock *Block = Worklist.pop_back_val();
        !VisitNewest(*Block, Block->Ops.size()))
      GoBack(*Block);
}
} // namespace

void visitReturnedRegisters(const MedFunc &Func, const TargetRegInfo &TRI,
                            llvm::function_ref<void(const MedVar &)> Visit) {
  if (Func.ReturnsNoValue)
    return;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      if (leavesInRegister(Func, TRI, Phi.Output))
        Visit(Phi.Output);
    for (const MedOp &Op : Block.Ops)
      if (leavesInRegister(Func, TRI, Op.Output))
        Visit(Op.Output);
  }
  if (!TRI.ReturnOperandIsValue)
    visitLastWrites(Func, TRI, TRI.IntReturnReg, Visit);
  if (TRI.IntReturnReg2 &&
      (!Func.ReturnType ||
       Func.ReturnType->Size > TRI.integerReturnWordBytes()))
    visitLastWrites(Func, TRI, TRI.IntReturnReg2, Visit);
}

namespace {
/// markProbingLoads for one settled function.
void markUnreadLoads(MedFunc &Func, const BinaryImage &Image,
                     const std::map<va_t, FrameByteRuns> &CallbackReads,
                     const DispatcherArguments *Called) {
  const Arch TheArch = Image.Arch;
  const BinaryFormat Format = Image.abiFormat();
  ProbingLoads Probes(Func, &Image, TheArch, Format, Called);
  if (!Probes.possible())
    return;
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::LOAD)
        Op.SourceObserved = false;
  llvm::DenseMap<ValueId, llvm::SmallVector<MedOp *, 1>, DCEValueKeyInfo>
      OpDefs;
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops)
      if (Op.Output.Id >= 0)
        OpDefs[idOf(Op.Output)].push_back(&Op);
  // The load a value is a copy or a part of.
  const auto LoadOf = [&](MedVar V) -> MedOp * {
    for (int Depth = 0; Depth < limits::kMaxStackPtrTraceDepth; ++Depth) {
      const auto Defs = OpDefs.find(idOf(V));
      if (V.Id < 0 || Defs == OpDefs.end() || Defs->second.size() != 1)
        return nullptr;
      MedOp &Op = *Defs->second.front();
      if (Op.Opcode == NdOp::LOAD)
        return &Op;
      if (!Op.NumInputs ||
          (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::SUBBYTES &&
           Op.Opcode != NdOp::INT_ZEXT && Op.Opcode != NdOp::INT_SEXT))
        return nullptr;
      V = Op.Inputs[0];
    }
    return nullptr;
  };
  for (MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      if (MedOp &Op = Block.Ops[I];
          Op.Opcode == NdOp::STORE && Op.NumInputs >= 2)
        if (const MedOp *Load = LoadOf(Op.Inputs[1]);
            Load && Probes.isTouch(Block, I, *Load))
          Op.SourceObserved = true;
  const std::optional<FrameByteRuns> Reads =
      frameReadsByCallbacks(Func, Format, CallbackReads);
  LiveValues Live(Func, TheArch, Format, Reads ? &*Reads : nullptr);
  for (MedBlock &Block : llvm::reverse(Func.Blocks))
    for (size_t I = Block.Ops.size(); I-- > 0;) {
      MedOp &Op = Block.Ops[I];
      if (Op.Opcode != NdOp::LOAD || isEssential(Op) ||
          Live.contains(Op.Output) || !Probes.mayFault(Block, I))
        continue;
      Op.SourceObserved = true;
      Live.keep(Block, Op);
    }
}
} // namespace

void markProbingLoads(std::vector<MedFunc> &Funcs, const BinaryImage &Image) {
  if (Image.ARMGameBoyAdvance || Image.abiFormat() != BinaryFormat::COFF ||
      Image.ExceptionMetadata.GoModule)
    return;
  // The tables name a callback whose parent is not among the functions too.
  std::map<va_t, DispatcherArguments> Called;
  if (const llvm::ArrayRef<uint64_t> Arguments =
          getTargetRegInfo(Image.Arch)
              .integerArgumentLayout(Image.abiFormat())
              .Registers;
      Arguments.size() >= 2) {
    const auto GivenItsFrame = [&](va_t Entry) -> DispatcherArguments & {
      DispatcherArguments &Given = Called[Entry];
      Given.Frame.insert(Arguments[1]);
      return Given;
    };
    for (const ExceptionFunction &EH : Image.ExceptionMetadata.Functions) {
      if (EH.SEH)
        for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
          if (Scope.Kind == SEHScopeKind::Filter)
            GivenItsFrame(Scope.FilterOrFinallyVA).Exception = Arguments[0];
          else if (Scope.Kind == SEHScopeKind::Finally)
            GivenItsFrame(Scope.FilterOrFinallyVA);
        }
      if (EH.Cxx) {
        for (const CxxUnwindAction &Action : EH.Cxx->UnwindMap)
          if (Action.Kind == CxxUnwindAction::ActionKind::Direct)
            GivenItsFrame(Action.ActionVA);
        for (const CxxTryBlock &Try : EH.Cxx->TryBlocks)
          for (const CxxCatchHandler &Catch : Try.Handlers)
            GivenItsFrame(Catch.HandlerVA);
      }
    }
  }
  for (const MedFunc &Func : Funcs)
    for (const auto &[Callback, Registers] : Func.SEHFuncletRegisters)
      for (const auto &[Register, Value] : Registers)
        if (Value.ValueKind == SEHFuncletRegisterValue::Kind::EntryStackOffset)
          Called[Callback].Frame.insert(Register);
  const std::map<va_t, FrameByteRuns> CallbackReads =
      callbackFrameReads(Funcs, Image);
  std::vector<uint64_t> Weights;
  for (MedFunc &Func : Funcs) {
    uint64_t Weight = 1;
    for (const MedBlock &Block : Func.Blocks)
      Weight += Block.Ops.size();
    Weights.push_back(Weight);
  }
  const auto CalledWith =
      [&](const MedFunc &Func) -> const DispatcherArguments * {
    const auto Found = Called.find(Func.Entry);
    return Found == Called.end() ? nullptr : &Found->second;
  };
  parallelForEachWeighted(Weights, [&](auto Claim, size_t N) {
    for (size_t I; (I = Claim()) < N;)
      markUnreadLoads(Funcs[I], Image, CallbackReads, CalledWith(Funcs[I]));
  });
}

} // namespace neverd
