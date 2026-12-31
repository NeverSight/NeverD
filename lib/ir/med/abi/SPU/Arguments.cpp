//===- Arguments.cpp - SPU register arguments ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep the complete value when a leaf observes a nonpreferred word of
/// an argument, without widening unused SIMD lanes in scalar arithmetic.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/SPU/Arguments.h"

#include "../MedABIPassDetail.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedDCE.h"
#include "neverd/ir/med/MedRegisterRecord.h"
#include "neverd/lift/SPU/SPURegisters.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <limits>

namespace neverd::spu {
namespace {

bool entryWord(const MedOp &Op) {
  return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
         Op.Output.Kind == MedVar::Reg && Op.Output.SSAVer == 0 &&
         Op.Output.Size == kWordBytes && Op.Inputs[0] == Op.Output &&
         Op.Inputs[0].RegOff == Op.Output.RegOff &&
         Op.Inputs[0].Size == kWordBytes;
}

// The ABI names register positions, including any unused ones between
// two arguments. Never derive the position from the order of first use.
unsigned position(uint64_t Reg) {
  if (Reg < word(kFirstArgument) || Reg >= word(kLastArgument + 1) ||
      Reg % kWordBytes)
    return kArgumentCount;
  return (Reg - word(kFirstArgument)) / kQuadwordBytes;
}

// Follow the same edges and return definitions as byte demand. A transfer
// outside the graph could read arguments we cannot see here.
bool leafBody(const MedFunc &Func, size_t &Definitions, bool &Returns) {
  const MedBlockIdIndex Index(Func);
  if (!Index.unique())
    return false;

  bool Stops = false;
  for (const auto &B : Func.Blocks) {
    if (B.isRuntimeEntry() || !B.ExceptionalSuccs.empty() ||
        (&B != &Func.Blocks.front() && B.Preds.empty()))
      return false;
    Definitions += B.Phis.size() + B.Ops.size();
    bool Exits = false;
    for (const auto &Op : B.Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INDIR_BR)
        return false;
      if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
        if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
            llvm::none_of(B.Succs, [&](int Id) {
              const auto *Target = Index.first(Id);
              return Target && Target->StartAddr == Op.Inputs[0].ConstVal;
            }))
          return false;
      } else if (Op.Opcode == NdOp::RETURN) {
        if (Func.ReturnsNoValue || &Op != &B.Ops.back())
          return false;
        Exits = Returns = true;
      } else if (Op.Opcode == NdOp::INTRINSIC) {
        if (!hasValidMedIntrinsicId(Op))
          return false;
        const auto E = effect(static_cast<Intrinsic>(Op.Inputs[0].ConstVal));
        if (!E || E->Id == Intrinsic::SPUCallIndirect ||
            !spuEffectMedShapeIsValid(Op, Arch::SPU, *E))
          return false;
        if (E->terminates()) {
          if (&Op != &B.Ops.back() || !B.Succs.empty())
            return false;
          Exits = Stops = true;
        }
      }
    }
    // Conditional returns have a successor on their fallthrough path.
    if (!Exits && B.Succs.empty())
      return false;
  }
  return Stops || Returns;
}

void recoverLeaf(MedFunc &Func) {
  if (Func.Blocks.empty() || Func.AnalysisOnly || Func.SkippedSSA ||
      Func.Params.empty() || Func.Params.size() > kArgumentCount ||
      Func.ExactRegisterParameters || Func.StackArgumentsOnly ||
      !Func.IntegerArgumentRegisters.empty() || Func.SourceTypeHint ||
      Func.SourceParametersBound || Func.IsVariadic ||
      !Func.CallInfos.empty() || !Func.MultiReturn.empty() ||
      Func.TypedParams.size() != Func.Params.size())
    return;
  auto &Block = Func.Blocks.front();
  auto &Ops = Block.Ops;
  if (!Block.isFunctionEntry(Func.Entry) || Ops.empty() ||
      !Block.Phis.empty() || !Block.Preds.empty())
    return;
  const auto End = llvm::find_if_not(Ops, entryWord);
  auto Entries = llvm::make_range(Ops.begin(), End);
  auto Nonpreferred = [&](const MedOp &Op) {
    const auto Reg = Op.Output.RegOff;
    const auto I = position(Reg);
    return I < Func.Params.size() && Reg != word(kFirstArgument + I) &&
           Func.Params[I].RegOff == word(kFirstArgument + I) &&
           Func.Params[I].Size == kWordBytes;
  };
  if (llvm::none_of(Entries, Nonpreferred))
    return;

  size_t Definitions = 0;
  bool Returns = false;
  if (!leafBody(Func, Definitions, Returns))
    return;
  const auto &TRI = getTargetRegInfo(Arch::SPU);
  MedByteDemand Demand(TRI, false);
  // RETURN still carries the link. The preferred word reaching each exit
  // may be a phi or a value left by an earlier block. Effects such as a
  // channel write before STOP separately demand all their operand bytes.
  bool Result = false;
  visitReturnedRegisters(Func, TRI, [&](const MedVar &V) {
    Demand.need(V, medBytesOf(V));
    Result = true;
  });
  Demand.settle(Func, Definitions);
  // Register discovery also sees the inputs of unused computations.
  // Drop only a trailing run of dead positions. A gap before a later
  // input still occupies an argument register, whatever its width.
  std::bitset<kArgumentCount> Packed;
  unsigned Count = 0;
  for (const auto &Op : Entries) {
    const auto I = position(Op.Output.RegOff);
    if (I >= Func.Params.size() || !Demand.reads(Op.Output))
      continue;
    Count = std::max(Count, I + 1);
    if (Nonpreferred(Op))
      Packed.set(I);
  }
  if ((!Returns || Result) && Count < Func.Params.size()) {
    for (unsigned I = Count; I < Func.Params.size(); ++I) {
      const auto &P = Func.Params[I];
      if (P.RegOff != word(kFirstArgument + I) || P.Size != kWordBytes ||
          Demand.reads(P))
        return;
    }
    Func.Params.resize(Count);
    Func.TypedParams.resize(Count);
  }
  if (Packed.none())
    return;
  auto Next = freshMedIdentities(Func).first;
  if (Next > std::numeric_limits<int>::max() - static_cast<int>(Packed.count()))
    return;
  for (unsigned I = 0; I < Func.Params.size(); ++I) {
    if (!Packed.test(I))
      continue;
    auto &Param = Func.Params[I];
    Param.Id = Next++;
    Param.Size = kQuadwordBytes;
    Func.TypedParams[I].Type =
        NdType::makeInt(kQuadwordBytes, /*Signed=*/false);
  }
  // Keep the register live-ins contiguous at the head of the block.
  // A scalar argument may first be read after a packed one.
  // Read the parameter directly. A synthetic register COPY would be
  // counted as a 128-bit result when the argument arrives in r3.
  const auto Start =
      std::stable_partition(Ops.begin(), End, [&](const MedOp &Op) {
        const auto I = position(Op.Output.RegOff);
        return I >= Func.Params.size() || !Packed.test(I);
      });
  for (auto &Op : llvm::make_range(Start, End)) {
    const auto Reg = Op.Output.RegOff;
    const auto I = position(Reg);
    const auto LaneOffset = Reg - word(kFirstArgument + I);
    Op.Opcode = NdOp::SUBBYTES;
    Op.Inputs[0] = Func.Params[I];
    Op.Inputs[0].Kind = MedVar::Param;
    Op.addInput(MedVar::makeConst(kQuadwordBytes - kWordBytes - LaneOffset,
                                  kWordBytes,
                                  ConstantAddressProvenance::Scalar));
  }
}

// A word written only on a loop back edge can also carry the original
// device state into the first call. That path is not evidence of a C
// argument. Follow PHIs, but keep a preferred word that the code itself
// uses (for instance the callback target or an arithmetic operand).
unsigned argumentWord(uint64_t At) {
  return (At - word(kFirstArgument)) / kWordBytes;
}

ArgumentWords callbackInputs(const MedFunc &Func) {
  const auto &TRI = getTargetRegInfo(Arch::SPU);
  MedByteDemand Staged(TRI, false), Physical(TRI, false);
  for (const auto &B : Func.Blocks) {
    for (const auto &P : B.Phis) {
      Staged.define(P);
      Physical.define(P);
    }
    for (const auto &Op : B.Ops) {
      if (Op.Dead || entryWord(Op))
        continue;
      bool Stage = hasValidMedIntrinsicId(Op) &&
                   Op.Inputs[0].ConstVal ==
                       static_cast<uint64_t>(Intrinsic::SPUCallWord);
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const auto &V = Op.Inputs[I];
        if (V.Kind == MedVar::Reg && position(V.RegOff) < kArgumentCount)
          (Stage ? Staged : Physical).need(V, medBytesOf(V));
      }
    }
  }
  Staged.settle();
  Physical.settle();
  ArgumentWords FromDevice, Reads;
  for (const auto &Op : Func.Blocks.front().Ops) {
    if (!entryWord(Op))
      break;
    const auto &V = Op.Output;
    if (position(V.RegOff) >= kArgumentCount)
      continue;
    const auto W = argumentWord(V.RegOff);
    if (Physical.reads(V))
      Reads.set(W);
    if (V.RegOff % kQuadwordBytes || Staged.reads(V))
      FromDevice.set(W);
  }
  return FromDevice & ~scalarParameterWords(Reads);
}

bool bindRegisters(MedFunc &Func, const ArgumentWords *Arguments) {
  auto &Ops = Func.Blocks.front().Ops;
  const auto End = llvm::find_if_not(Ops, entryWord);
  const auto FrameRegister = [&](uint64_t At) {
    if (Arguments)
      return position(At) < kArgumentCount && Arguments->test(argumentWord(At));
    return (At >= word(kLinkRegister) && At < word(kStackRegister + 1)) ||
           (At >= word(kFirstSaved) && At < word(kRegisterCount));
  };
  const auto Register = [](uint64_t At) {
    return static_cast<unsigned>((At - word(0)) / kQuadwordBytes);
  };
  const auto Entries = llvm::make_range(Ops.begin(), End);
  if (llvm::none_of(Entries, [&](const MedOp &Op) {
        return FrameRegister(Op.Output.RegOff);
      }))
    return false;

  // RETURN consumes the masked link as a destination. Only an independent
  // data use needs a machine value in the source. Seed demand from actual
  // return registers and effects, as for packed arguments.
  const auto &TRI = getTargetRegInfo(Arch::SPU);
  MedByteDemand Demand(TRI, false);
  visitReturnedRegisters(
      Func, TRI, [&](const MedVar &V) { Demand.need(V, medBytesOf(V)); });
  for (const auto &C : Func.CallInfos)
    for (const auto &Arg : C.Args)
      Demand.need(Arg, medBytesOf(Arg));
  for (const auto &B : Func.Blocks) {
    for (const auto &Phi : B.Phis)
      Demand.define(Phi);
    for (const auto &Op : B.Ops)
      if (!Op.Dead && Op.Opcode != NdOp::RETURN)
        Demand.define(Op);
  }
  Demand.settle();
  std::bitset<kRegisterCount> Incoming;
  bool Offset = false;
  for (const auto &Op : Entries) {
    const auto At = Op.Output.RegOff;
    if (!FrameRegister(At) || !Demand.reads(Op.Output))
      continue;
    if (At == word(kStackRegister))
      Offset = true;
    else
      Incoming.set(Register(At));
  }
  if (Incoming.none() && !Offset)
    return false;
  auto Bind = [&](uint64_t At) {
    return (Offset && At == word(kStackRegister)) ||
           (FrameRegister(At) && Incoming.test(Register(At)));
  };
  // Keep the copies of incoming arguments contiguous for ABI recovery.
  const auto Start =
      std::stable_partition(Ops.begin(), End, [&](const MedOp &Op) {
        return !Bind(Op.Output.RegOff);
      });

  auto Scalar = [](uint64_t Bits, uint16_t Size) {
    return MedVar::makeConst(Bits, Size, ConstantAddressProvenance::Scalar);
  };
  // A save of r80-r127 can be observed by a callee even when its
  // restore has no data users. Read each required device register once.
  llvm::SmallVector<MedOp, 2> Reads;
  std::array<unsigned, kRegisterCount> ReadFor{};
  auto Next = Incoming.any() ? freshMedIdentities(Func).first : 0;
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    if (!Incoming.test(R))
      continue;
    ReadFor[R] = Reads.size();
    if (Next == std::numeric_limits<int>::max())
      throw LowToMedConversionError("SPU register identity overflow");
    auto &Op = Reads.emplace_back();
    Op.Opcode = NdOp::INTRINSIC;
    Op.Addr = Func.Entry;
    Op.Output.Id = Next++;
    Op.Output.Size = kQuadwordBytes;
    Op.Output.TheArch = Arch::SPU;
    Op.addInput(Scalar(static_cast<uint64_t>(Intrinsic::SPUEntryRegister),
                       sizeof(Intrinsic)));
    Op.addInput(Scalar(R, kWordBytes));
  }
  for (auto &Op : llvm::make_range(Start, End)) {
    const auto At = Op.Output.RegOff;
    if (At == word(kStackRegister) && !Incoming.test(kStackRegister)) {
      Op.Opcode = NdOp::INTRINSIC;
      Op.Inputs[0] = Scalar(static_cast<uint64_t>(Intrinsic::SPUStackPointer),
                            sizeof(Intrinsic));
      continue;
    }
    const auto R = Register(At);
    const auto Offset = At - word(R);
    Op.Opcode = NdOp::SUBBYTES;
    Op.Inputs[0] = Reads[ReadFor[R]].Output;
    Op.addInput(Scalar(kQuadwordBytes - kWordBytes - Offset, kWordBytes));
  }
  Ops.insert(Start, Reads.begin(), Reads.end());

  // Keep device values distinct from the host calling convention
  // without changing any SSA edge.
  auto Local = [&](MedVar &V) {
    if (V.Kind == MedVar::Reg && (!Arguments || V.SSAVer == 0) &&
        Bind(V.RegOff)) {
      V.Kind = MedVar::Temp;
      V.StackOff = 0;
    }
  };
  for (auto &Block : Func.Blocks) {
    for (auto &Phi : Block.Phis) {
      Local(Phi.Output);
      for (auto &[From, Value] : Phi.Args)
        Local(Value);
    }
    for (auto &Op : Block.Ops) {
      Local(Op.Output);
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Local(Op.Inputs[I]);
    }
  }
  return true;
}

} // namespace

bool bindLocalRegisters(MedFunc &Func) { return bindRegisters(Func, nullptr); }

void bindCallbackInputs(MedFunc &Func) {
  if (Func.Blocks.empty())
    return;
  const auto Words = callbackInputs(Func);
  if (Words.any())
    bindRegisters(Func, &Words);
}

void recoverPackedArguments(llvm::MutableArrayRef<MedFunc> Functions) {
  // Calls still bind scalar words. A wider interface needs agreement
  // from every caller in this projection.
  llvm::DenseSet<va_t> Called;
  for (const auto &Func : Functions) {
    for (const auto &C : Func.CallInfos)
      if (!C.IsIndirect || C.TargetAddr)
        Called.insert(C.TargetAddr);
    for (const auto &B : Func.Blocks)
      for (const auto &Op : B.Ops)
        if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
             Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) &&
            Op.NumInputs && Op.Inputs[0].isConst())
          Called.insert(Op.Inputs[0].ConstVal);
  }
  for (auto &Func : Functions)
    if (!Called.contains(Func.Entry))
      recoverLeaf(Func);
}

} // namespace neverd::spu
