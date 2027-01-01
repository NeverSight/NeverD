//===- PipelineKeptReturnRegister.cpp - Preserved return registers ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the caller's own value after a call that leaves it intact.
//===----------------------------------------------------------------------===//

#include "PipelineReturnModelingDetail.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/ir/CallRegisterContract.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/FunctionNames.h"
#include "neverd/loader/LinkerThunk.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

namespace {
using ARMLeaves = llvm::DenseMap<va_t, unsigned>;

unsigned argumentBit(uint64_t Offset) {
  return 1U << (Offset / (armreg::R1 - armreg::R0));
}

/// Inspect every block before dead writes disappear. A leaf may test a
/// flag, raise a resumable UDF or return with POP {..., pc}. None of these
/// writes the caller's argument registers. A single possible write on
/// either branch rules out preservation of that word.
unsigned armLeafKeeps(const LowFunc &Func, const TargetRegInfo &TRI) {
  if (Func.AnalysisOnly || !Func.hasCompleteLiftCoverage() ||
      Func.Blocks.empty() || Func.Blocks.front().StartAddr != Func.Entry ||
      !Func.UnsafeIndirectBranchAddresses.empty())
    return 0;
  unsigned Kept = argumentBit(armreg::R0) | argumentBit(armreg::R1) |
                  argumentBit(armreg::R2) | argumentBit(armreg::R3);
  bool Returns = false;
  for (const auto &Block : Func.Blocks) {
    if (!Block.ExceptionalSuccs.empty() || Block.Ops.empty())
      return 0;
    const auto &Last = Block.Ops.back();
    if (Block.Succs.empty() != (Last.Opcode == NdOp::RETURN))
      return 0;
    bool PoppedPC = false;
    for (const LowOp &Op : Block.Ops) {
      switch (Op.Opcode) {
      case NdOp::RETURN:
        if (&Op != &Last || Op.NumInputs != 1 ||
            Op.Inputs[0] !=
                NdVar::reg(PoppedPC ? TRI.ProgramCounter : TRI.LinkRegister,
                           TRI.FullRegWidth))
          return 0;
        Returns = true;
        break;
      case NdOp::BRANCH:
      case NdOp::COND_BR:
        if (&Op != &Last || !Op.NumInputs || !Op.Inputs[0].isConst())
          return 0;
        break;
      case NdOp::INTRINSIC:
        if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
            Op.Inputs[0].Offset != unsigned(Intrinsic::ArmUdf) ||
            Op.Output.Size)
          return 0;
        break;
      case NdOp::COPY:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_MULT:
      case NdOp::INT_AND:
      case NdOp::INT_OR:
      case NdOp::INT_LEFT:
      case NdOp::INT_EQUAL:
      case NdOp::INT_LESS:
      case NdOp::BOOL_NOT:
      case NdOp::INT_SBOR:
      case NdOp::INT_SLESS:
      case NdOp::INT_ZEXT:
      case NdOp::SUBBYTES:
      case NdOp::LOAD:
      case NdOp::STORE:
        break;
      default:
        return 0;
      }
      const auto &Out = Op.Output;
      if (!Out.isReg() || TRI.isFlag(Out.Offset, Out.Size))
        continue;
      if (Out.Size != TRI.FullRegWidth || Out.Offset % TRI.FullRegWidth ||
          Out.Offset == TRI.LinkRegister)
        return 0;
      if (Out.Offset <= armreg::R3)
        Kept &= ~argumentBit(Out.Offset);
      if (Out.Offset != TRI.ProgramCounter)
        continue;
      if (PoppedPC || Op.Opcode != NdOp::COPY || Op.NumInputs != 1)
        return 0;
      if (!Op.Inputs[0].isConst()) {
        if (&Op == &Block.Ops.front() || Op.Addr != Last.Addr ||
            Last.Opcode != NdOp::RETURN || !Op.Inputs[0].isTemp())
          return 0;
        const LowOp &Load = *std::prev(&Op);
        if (Load.Addr != Op.Addr || Load.Opcode != NdOp::LOAD ||
            Load.Output != Op.Inputs[0])
          return 0;
        PoppedPC = true;
      }
    }
  }
  return Returns ? Kept : 0;
}

/// The value one register holds at a point, where one definition
/// reaches that point on every path.
class ValueOfRegister {
public:
  ValueOfRegister(const MedFunc &Func, const TargetRegInfo &TRI,
                  const ARMLeaves &PreservingLeaves)
      : Func(Func), TRI(TRI), PreservingLeaves(PreservingLeaves),
        Register(TRI.IntReturnReg) {}

  void track(uint64_t Offset) { Register = Offset; }

  /// Whether \p Op is a call the register keeps its value across: one
  /// whose ARM leaf keeps this word, or whose x64 summary shows it
  /// never writes RAX. On x64 this applies to calls made by platform
  /// code or by Go code of the register ABI, whose first argument RAX
  /// holds.  A Go write barrier returns its buffer space in a register of
  /// its own, which the lift hands back as the result, and code of Go's
  /// stack ABI returns in stack slots nothing models yet: the output of a
  /// call under either contract stays as it is.
  bool keptAcross(const MedOp &Op) const {
    if (TRI.TheArch == Arch::ARM)
      return Op.Opcode == NdOp::CALL && !Op.IsTailCall && !Op.SourceCallHint &&
             !Op.DoesNotReturn && Op.NumInputs && Op.Inputs[0].isConst() &&
             Op.RegisterContract == CallRegisterContract::Platform &&
             (PreservingLeaves.lookup(Op.Inputs[0].ConstVal) &
              argumentBit(Register));
    return (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
           !Op.SourceCallHint &&
           (Op.RegisterContract == CallRegisterContract::Platform ||
            Op.RegisterContract == CallRegisterContract::GoInternal) &&
           callPreservesRegisterBytes(Arch::X64, Op.CallPreservedGPRs,
                                      TRI.IntReturnReg, TRI.FullRegWidth);
  }

  /// What such a call gives the register by the lift's default: its output,
  /// or the leftover that replaced it when the result moved to the vector
  /// register (keepReplacedCallOutput).  Nullopt where it gives none.
  std::optional<MedVar> givenBy(const MedOp &Call) {
    if (holds(Call.Output))
      return Call.Output;
    if (Func.CallClobbers.empty())
      return std::nullopt;
    if (!Indexed) {
      for (const MedCallClobber &Clobber : Func.CallClobbers)
        if (Clobber.Value.Kind == MedVar::Reg &&
            Clobber.Value.Size == TRI.FullRegWidth)
          Clobbers.try_emplace(
              std::make_pair(Clobber.CallSiteId, Clobber.Value.RegOff),
              &Clobber.Value);
      Indexed = true;
    }
    if (const auto *Value = Clobbers.lookup({Call.CallSiteId, Register}))
      return *Value;
    return std::nullopt;
  }

  /// The value before op \p Index of block \p Block.  Nullopt where paths
  /// bring different values no PHI merges (the register was dead there
  /// while the call still defined it), where the function was entered with
  /// it, and where a callee left it and nothing names that.
  std::optional<MedVar> before(size_t Block, size_t Index) {
    if (IndexOf.empty())
      for (size_t I = 0; I < Func.Blocks.size(); ++I)
        IndexOf.emplace(Func.Blocks[I].Id, I);
    Visits = 0;
    State.assign(Func.Blocks.size(), {});
    return scan(Block, Index);
  }

private:
  enum class Progress : uint8_t { None, Visiting, Done };
  struct BlockState {
    Progress At = Progress::None;
    std::optional<MedVar> AtEnd;
  };

  bool holds(const MedVar &Value) const {
    return Value.Kind == MedVar::Reg && Value.RegOff == Register &&
           Value.Size == TRI.FullRegWidth;
  }

  std::optional<MedVar> scan(size_t Block, size_t Index) {
    const MedBlock &B = Func.Blocks[Block];
    for (size_t I = Index; I-- > 0;) {
      const MedOp &Op = B.Ops[I];
      if (keptAcross(Op))
        continue;
      if (holds(Op.Output))
        return Op.Output;
      if (const auto Other = llvm::find_if(Op.IntrinsicOutputs,
                                           [&](const MedVar &Output) {
                                             return Output.Kind ==
                                                        MedVar::Reg &&
                                                    Output.RegOff == Register;
                                           });
          Other != Op.IntrinsicOutputs.end())
        return holds(*Other) ? std::optional<MedVar>(*Other) : std::nullopt;
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      // A call that may write the register leaves what its callee left.
      if (Op.PreservesCallerSaved)
        continue;
      return givenBy(Op);
    }
    for (const PhiNode &Phi : B.Phis)
      if (holds(Phi.Output))
        return Phi.Output;
    if (B.Preds.empty() || !B.ExceptionalPreds.empty())
      return std::nullopt;
    // No PHI: every path brings one value, or the register was dead here.
    std::optional<MedVar> Common;
    for (const int Pred : B.Preds) {
      const auto From = IndexOf.find(Pred);
      if (From == IndexOf.end())
        return std::nullopt;
      BlockState &S = State[From->second];
      // A cycle with no definition of its own brings what entered it.
      if (S.At == Progress::Visiting)
        continue;
      if (S.At == Progress::None) {
        // Every block is asked for once.
        if (++Visits > Func.Blocks.size())
          return std::nullopt;
        S.At = Progress::Visiting;
        S.AtEnd = scan(From->second, Func.Blocks[From->second].Ops.size());
        S.At = Progress::Done;
      }
      if (!S.AtEnd)
        return std::nullopt;
      if (Common && medValueKey(*Common) != medValueKey(*S.AtEnd))
        return std::nullopt;
      Common = S.AtEnd;
    }
    return Common;
  }

  const MedFunc &Func;
  const TargetRegInfo &TRI;
  const ARMLeaves &PreservingLeaves;
  uint64_t Register;
  bool Indexed = false;
  llvm::DenseMap<std::pair<uint32_t, uint64_t>, const MedVar *> Clobbers;
  std::map<int, size_t> IndexOf;
  std::vector<BlockState> State;
  size_t Visits = 0;
};

/// What a call gave the caller, and the call's place.
struct CallResult {
  size_t Block, Index;
  MedVar Given;
};

/// Read the value \p Kept names for each result it holds.
void readKeptValues(MedFunc &MF, const MedValueMap<MedVar> &Kept) {
  // The value before one such call may be what an earlier one gave.
  const auto Resolved = [&](MedVar Value) {
    for (size_t Step = 0; Step <= Kept.size(); ++Step) {
      const auto Next = Kept.find(medValueKey(Value));
      if (Next == Kept.end())
        break;
      Value = Next->second;
    }
    return Value;
  };
  const auto Rewrite = [&](MedVar &Use) {
    if (Use.isConst() || !Kept.count(medValueKey(Use)))
      return;
    MedVar Value = Resolved(Use);
    // A read of a view keeps its width, which part of an address is none.
    if (Use.Size && Use.Size < Value.Size) {
      if (Value.isConst())
        Value = MedVar::makeConst(
            Value.ConstVal & llvm::maskTrailingOnes<uint64_t>(8 * Use.Size),
            Use.Size);
      Value.Size = Use.Size;
    }
    Use = Value;
  };
  for (MedBlock &Block : MF.Blocks) {
    for (PhiNode &Phi : Block.Phis)
      for (auto &Arm : Phi.Args)
        Rewrite(Arm.second);
    for (MedOp &Op : Block.Ops)
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        Rewrite(Op.Inputs[I]);
  }
  for (MedCallInfo &Call : MF.CallInfos)
    for (MedVar &Argument : Call.Args)
      Rewrite(Argument);
}
} // namespace

void readReturnedArguments(const BinaryImage &Img, PipelineResult &Result,
                           const std::map<va_t, std::string> &Names,
                           const std::map<va_t, std::string> *ImageNames,
                           const DebugContext *Dbg) {
  if (!Img.isCOFF())
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  // The calls whose whole result register has a name.
  struct Site {
    MedFunc *Func;
    CallResult Call;
    const MedCallInfo *Info;
    /// The function the call reaches, past a thunk that only jumps on.
    va_t Callee;
  };
  std::vector<Site> Sites;
  std::set<va_t> Callees;
  for (MedFunc &MF : Result.MedFuncs) {
    llvm::DenseMap<int, size_t> Blocks;
    for (size_t B = 0; B < MF.Blocks.size(); ++B)
      Blocks.try_emplace(MF.Blocks[B].Id, B);
    for (const MedCallInfo &Info : MF.CallInfos) {
      const auto Block = Blocks.find(Info.BlockId);
      if (Info.IsIndirect || Info.Args.empty() || Block == Blocks.end() ||
          Info.OpIdx < 0 ||
          static_cast<size_t>(Info.OpIdx) >=
              MF.Blocks[Block->second].Ops.size())
        continue;
      const MedVar &Given = MF.Blocks[Block->second].Ops[Info.OpIdx].Output;
      if (Given.Kind != MedVar::Reg || Given.RegOff != TRI.IntReturnReg ||
          Given.Size != TRI.FullRegWidth)
        continue;
      // 32-bit x86 passes the object in ECX, before the arguments its caller
      // pushes: the first argument only where a register one was found.
      if (Img.Arch == Arch::X86 && (Info.IntegerRegisterArgCount <= 0 ||
                                    Info.ArgumentsInCalleeRegisterOrder))
        continue;
      const va_t Callee = forwardedEntry(Img, Info.TargetAddr);
      Sites.push_back({&MF,
                       {Block->second, static_cast<size_t>(Info.OpIdx), Given},
                       &Info,
                       Callee});
      Callees.insert(Callee);
    }
  }
  if (Sites.empty())
    return;
  std::map<va_t, std::string> Scanned;
  if (!ImageNames)
    ImageNames = &(Scanned = functionNamesAt(Img, Callees));
  std::map<va_t, unsigned> Returned;
  for (const va_t Callee : Callees) {
    if (llvm::any_of(llvm::ArrayRef<const std::map<va_t, std::string> *>(
                         {&Names, ImageNames}),
                     [&](const std::map<va_t, std::string> *Known) {
                       const auto Name = Known->find(Callee);
                       return Name != Known->end() &&
                              isMsvcConstructorName(Name->second);
                     }))
      Returned.try_emplace(Callee, 0);
    else if (Dbg)
      if (const auto Stated = Dbg->resolveCallSignature(Callee);
          Stated && Stated->ReturnedParameter)
        Returned.try_emplace(Callee, *Stated->ReturnedParameter);
  }
  for (size_t First = 0, End; First < Sites.size(); First = End) {
    MedValueMap<MedVar> Kept;
    for (End = First;
         End < Sites.size() && Sites[End].Func == Sites[First].Func; ++End) {
      const Site &S = Sites[End];
      const auto Position = Returned.find(S.Callee);
      if (Position == Returned.end() || Position->second >= S.Info->Args.size())
        continue;
      const MedVar &Argument = S.Info->Args[Position->second];
      if (Argument.Kind == MedVar::Unspecified ||
          Argument.Size != S.Call.Given.Size)
        continue;
      Kept.try_emplace(medValueKey(S.Call.Given), Argument);
    }
    if (!Kept.empty())
      readKeptValues(*Sites[First].Func, Kept);
  }
}

void keepCallersValueInReturnRegister(const BinaryImage &Img,
                                      PipelineResult &Result) {
  // On AArch64 the return register is also the first argument's: a callee
  // that never writes it hands that argument back, which the return
  // contracts settle (ReturnedValue::Incoming), and the lift already gives
  // such a call no output where the callee writes no vector register.
  if (Img.Arch != Arch::X64 && Img.Arch != Arch::ARM)
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  ARMLeaves PreservingLeaves;
  if (Img.Arch == Arch::ARM) {
    for (const auto &Body : Result.LowFuncs)
      if (unsigned Kept = armLeafKeeps(Body, TRI);
          Kept && !Img.functionHasBytePatch(Body.Entry) &&
          !Img.findImportStubAt(Body.Entry))
        PreservingLeaves.try_emplace(Body.Entry, Kept);
    if (PreservingLeaves.empty())
      return;
  }
  for (MedFunc &MF : Result.MedFuncs) {
    std::vector<CallResult> Sites;
    ValueOfRegister Values(MF, TRI, PreservingLeaves);
    for (size_t B = 0; B < MF.Blocks.size(); ++B)
      for (size_t I = 0; I < MF.Blocks[B].Ops.size(); ++I) {
        const MedOp &Op = MF.Blocks[B].Ops[I];
        if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
          continue;
        auto Collect = [&](uint64_t Register) {
          Values.track(Register);
          if (Values.keptAcross(Op))
            if (const std::optional<MedVar> Given = Values.givenBy(Op))
              Sites.push_back({B, I, *Given});
        };
        Collect(TRI.IntReturnReg);
        if (Img.Arch == Arch::ARM && !MF.CallClobbers.empty())
          for (auto Reg : {armreg::R1, armreg::R2, armreg::R3})
            Collect(Reg);
      }
    if (Sites.empty())
      continue;
    // What each such call gave is the value the register held before it.
    MedValueMap<MedVar> Kept;
    for (const CallResult &S : Sites) {
      Values.track(S.Given.RegOff);
      if (const std::optional<MedVar> Before = Values.before(S.Block, S.Index))
        Kept.try_emplace(medValueKey(S.Given), *Before);
    }
    if (Kept.empty())
      continue;
    readKeptValues(MF, Kept);
    // The callee gives no result.
    for (const CallResult &S : Sites) {
      if (!Kept.count(medValueKey(S.Given)))
        continue;
      MedOp &Call = MF.Blocks[S.Block].Ops[S.Index];
      if (medValueKey(Call.Output) == medValueKey(S.Given)) {
        Call.Output = MedVar{};
        Call.Output.Id = -1;
        Call.Output.Size = 0;
      }
    }
    llvm::erase_if(MF.CallClobbers, [&](const MedCallClobber &Clobber) {
      return Kept.count(medValueKey(Clobber.Value));
    });
  }
}

} // namespace neverd
