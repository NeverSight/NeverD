//===- PipelineMedIR.cpp - MedIR pipeline stage --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// LowIR-to-MedIR conversion for the decompilation pipeline.
///
//===----------------------------------------------------------------------===//

#include "../ir/AArch64/AArch64PrivateRegisters.h"
#include "AArch64LinuxCallProbes.h"
#include "MIPS/MIPS16ReturnAdapter.h"
#include "PipelineCallAbiDetail.h"
#include "PipelineDebugReceivers.h"
#include "PipelineIncomingStack.h"
#include "PipelineLowIRDetail.h"
#include "PipelineMedAudit.h"
#include "PipelineRegisterCalls.h"
#include "PipelineReturnModelingDetail.h"
#include "PipelineSEHRuntimeMemory.h"
#include "PipelineSourceStackAccesses.h"
#include "PipelineTrimStorage.h"
#include "X86/I386OutputCalls.h"
#include "X86/X64CallRCX.h"
#include "X86/X64FillReturn.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/debug/DWARFLoader.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/AArch64/LinuxRoutineSignature.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowInstructionOperations.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/low/SEHArm64Cookie.h"
#include "neverd/ir/low/SourceCallOccurrence.h"
#include "neverd/ir/low/ThumbCxxFrame.h"
#include "neverd/ir/low/X86/X86LinuxRetpoline.h"
#include "neverd/ir/med/AArch64/AArch64LinuxCallbacks.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/ir/med/AArch64/ARM64CxxFrame.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MIPS/MIPSReturnTargets.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedBoundCallStackArguments.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallReturnReads.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedDominatedSelects.h"
#include "neverd/ir/med/MedFrameRegions.h"
#include "neverd/ir/med/MedProbingLoads.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/SPU/Arguments.h"
#include "neverd/ir/med/X86/WindowsStartup.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARM64CxxCatch.h"
#include "neverd/loader/COFF/ARM64UnwindFrame.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/ELF/ELFIndexedData.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#define DEBUG_TYPE "neverd-pipeline"

namespace neverd {

MedStackProjection medStackProjection(const PipelineOptions &Options) {
  return !Options.MedAnalysisOnly && !Options.PatchMode &&
                 (!Options.LiftMode || Options.SourceProjection)
             ? MedStackProjection::Source
             : MedStackProjection::Machine;
}

bool refusalFailsRun(const PipelineOptions &Options) {
  return !Options.OnlyFunctionEntries.empty() && !Options.OmitRefusedFunctions;
}

// Recover the observed call operands of a closed scalar arithmetic leaf.
// The complete block must write its ABI result, return through the incoming
// link, and have no other register, memory or control effects. MIPS keeps the
// status effects of the arithmetic itself.
std::optional<FloatingCallArguments> scalarFloatingLeaf(const LowFunc &F,
                                                        Arch A) {
  if (F.Blocks.size() != 1 || !F.hasCompleteLiftCoverage() ||
      F.ModuleAnalysisRoots.size() > 1)
    return std::nullopt;
  const auto &B = F.Blocks.front();
  if (!B.Succs.empty() || !B.Preds.empty() || !B.ExceptionalSuccs.empty() ||
      !B.ExceptionalPreds.empty() || B.Ops.size() < 2 || B.Ops.size() > 4 ||
      B.Ops.back().Opcode != NdOp::RETURN || B.Ops.back().NumInputs != 1)
    return std::nullopt;
  const auto &TRI = getTargetRegInfo(A);
  const bool MIPS = isMIPSN32(A);
  const NdVar Link = NdVar::reg(TRI.LinkRegister, TRI.addressRegisterBytes());
  NdVar Target = Link;
  const auto ResultReg = NdVar::reg(TRI.FPReturnReg, 8);
  std::optional<NdVar> Result;
  unsigned Arguments = 0;
  for (const LowOp &Op : llvm::ArrayRef(B.Ops).drop_back()) {
    if (Op.Output.isTemp() && Op.Output.Size == Link.Size &&
        (!Result || *Result != Op.Output) &&
        ((MIPS && Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0] == Link) ||
         (!MIPS && Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2 &&
          Op.Inputs[0] == Link && Op.Inputs[1].isConst() &&
          Op.Inputs[1].Size == 4 &&
          uint32_t(Op.Inputs[1].Offset) == ~uint32_t(3)))) {
      Target = Op.Output;
      continue;
    }
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Result &&
        Op.Inputs[0] == *Result && Op.Output == ResultReg) {
      Result = ResultReg;
      continue;
    }
    if (Result || Op.Output.Size != 8 || Op.Output == Target ||
        (!Op.Output.isTemp() && Op.Output != ResultReg))
      return std::nullopt;
    // The two operands: of an intrinsic, those behind its number.
    unsigned First = 0;
    if (MIPS) {
      if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs != 3 ||
          !Op.Inputs[0].isConst())
        return std::nullopt;
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
      if (Id != Intrinsic::MIPSFPADD_D && Id != Intrinsic::MIPSFPMUL_D)
        return std::nullopt;
      First = 1;
    } else if (Op.NumInputs != 2 ||
               (Op.Opcode != NdOp::FLOAT_ADD && Op.Opcode != NdOp::FLOAT_MULT))
      return std::nullopt;
    for (unsigned I = First; I < First + 2; ++I) {
      if (Op.Inputs[I] == NdVar::reg(TRI.FPParamRegs[0], 8))
        Arguments |= 1;
      else if (Op.Inputs[I] == NdVar::reg(TRI.FPParamRegs[1], 8))
        Arguments |= 2;
      else
        return std::nullopt;
    }
    Result = Op.Output;
  }
  if (Result != ResultReg || (Arguments != 1 && Arguments != 3) ||
      B.Ops.back().Inputs[0] != Target || (!MIPS && Target == Link))
    return std::nullopt;
  if (auto Error = validateLowInstructionBoundaries(
          F, LowInstructionBoundaryRequirement::Required)) {
    llvm::consumeError(std::move(Error));
    return std::nullopt;
  }
  const unsigned Count = Arguments == 1 ? 1 : 2;
  if (MIPS) {
    const auto Double = NdType::makeFloat(8);
    return floatingCallArguments(A, BinaryFormat::ELF, Double,
                                 std::vector<TypeRef>(Count, Double));
  }
  FloatingCallArguments Signature;
  Signature.ParameterBytes.assign(Count, 8);
  Signature.ReturnBytes = 8;
  return Signature;
}

void prepareMedStackAccesses(MedFunc &Func, const LowFunc &Source,
                             const BinaryImage &Image,
                             MedStackProjection Projection,
                             const MedCallReturnRanges *CallReturns,
                             bool WaitForCalleeFacts,
                             bool CallFreeMachineSource) {
  Func.EntryKind = functionEntryKind(Func, Image.stackEntryKindAt(Func.Entry),
                                     Image.Arch, Image.abiFormat());
  // Tentative display bodies retain their physical operations. Native source
  // frame proofs cannot reject that view or turn it into an executable ABI.
  if (Projection != MedStackProjection::Source || Func.AnalysisOnly)
    return;
  simplifyProvenStackAlignment(Func, Image.Arch, Image.abiFormat(),
                               Func.EntryKind);
  // Loads of CALL return slots wait for settled calls and returns
  // (refuseObservedCallReturnReads); other refusals are final now.
  std::string Diagnostic;
  Func.CallReturnReads.clear();
  bool NeedsCalleeFacts = false;
  if (!CallFreeMachineSource &&
      !preserveSourceCallReturnWrites(
          Func, Image, Diagnostic, sourceCallReturnReadWork(Func), &Source,
          CallReturns, &Func.CallReturnReads,
          WaitForCalleeFacts ? &NeedsCalleeFacts : nullptr))
    throw LowToMedConversionError(Diagnostic);
  // A callee's return range may bound the dynamic stack below such a CALL and
  // prove the load. Retry with those facts instead of deferring it now.
  if (NeedsCalleeFacts && !Func.CallReturnReads.empty())
    throw LowToMedConversionError(
        "source frame in " + Func.Name +
        ": a CALL return-slot proof waits for callee return ranges");
  markSourceStackAccesses(Func, Image.Arch, Image.abiFormat(), Func.EntryKind,
                          &Image);
  markUnreadPushes(Func, Image.Arch, Image.abiFormat());
  if (Image.Arch == Arch::AArch64 && !Func.FrameSize && !Func.FrameHeadroom) {
    const auto &Registers = getTargetRegInfo(Image.Arch);
    const bool AuthenticatesWithSP =
        llvm::any_of(Func.Blocks, [&](const auto &Block) {
          return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
            if (!hasValidMedIntrinsicId(Op) || Op.NumInputs != 3 ||
                !isAArch64PAuthIntrinsic(
                    static_cast<Intrinsic>(Op.Inputs[0].ConstVal)))
              return false;
            const MedVar &Modifier = Op.Inputs[2];
            return Modifier.Kind == MedVar::Reg && Modifier.SSAVer == 0 &&
                   Modifier.RegOff == Registers.StackPointer;
          });
        });
    // Even a frameless sign/authenticate pair needs the source stack base.
    if (AuthenticatesWithSP)
      Func.FrameHeadroom = Registers.PointerSize;
  }
}

MedCallReturnRanges sourceCallReturnRanges(const BinaryImage &Image,
                                           const PipelineResult &Result) {
  MedCallReturnRanges Ranges;
  if (!getTargetRegInfo(Image.Arch).ReturnOperandIsValue)
    return Ranges;
  const size_t Total = Result.LowFuncs.size();
  std::vector<std::optional<MedIntegerReturnRange>> Proven(Total);
  std::vector<uint64_t> Weight(Total, 1);
  for (size_t I = 0; I < Total; ++I)
    for (const auto &Block : Result.LowFuncs[I].Blocks)
      Weight[I] += Block.Ops.size();
  parallelForEachWeighted(Weight, [&](auto Claim, size_t N) {
    for (size_t I; (I = Claim()) < N;)
      Proven[I] =
          integerReturnRange(Result.MedFuncs[I], Result.LowFuncs[I], Image);
  });
  for (size_t I = 0; I < Total; ++I)
    if (Proven[I])
      Ranges.try_emplace(Result.LowFuncs[I].Entry, *Proven[I]);
  return Ranges;
}

SourceStackScan sourceStackScanOf(const MedFunc &Func,
                                  const BinaryImage &Image) {
  SourceStackScan Scan;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Arguments = TRI.integerArgumentLayout(Image.abiFormat());
  Scan.Candidate = Func.Params.size() > Arguments.Registers.size();
  for (const auto &Block : Func.Blocks) {
    Scan.Weight += Block.Ops.size();
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
          !Op.SourceCallHint)
        Scan.Calls.push_back(Op.Inputs[0].ConstVal);
      Scan.Candidate |= forwardsSourceEntryRegister(Op, Arguments);
      if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2)
        Scan.Candidate |= Op.Inputs[1].Kind == MedVar::Reg &&
                          Op.Inputs[1].SSAVer == 0 &&
                          Arguments.registerIndex(Op.Inputs[1].RegOff) >= 0;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
        Scan.Candidate |= Op.Inputs[0].Kind == MedVar::Reg &&
                          Op.Inputs[0].SSAVer == 0 &&
                          Op.Inputs[0].Size < TRI.PointerSize &&
                          Arguments.registerIndex(Op.Inputs[0].RegOff) >= 0;
    }
  }
  return Scan;
}

std::shared_ptr<OmittedCalleeMemo::Conversion::PreparedSource>
prepareSourceStackBody(const MedFunc &Source, const BinaryImage &Image,
                       bool KeepPrologueSaves) {
  using PreparedSource = OmittedCalleeMemo::Conversion::PreparedSource;
  // Marked where it is kept: the spills name its operations.
  auto Prepared = std::make_shared<PreparedSource>(PreparedSource{Source, {}});
  MedFunc &Func = Prepared->Body;
  markSourceStackAccesses(Func, Image.Arch, Image.abiFormat(), Func.EntryKind,
                          &Image, &Prepared->OverwrittenSpills);
  // Selected bodies also carry this phase's complete borrowed-frame proof.
  // Keep that source fact, but never promote it into an overwrite receipt.
  if (KeepPrologueSaves)
    for (size_t B = 0; B < Source.Blocks.size(); ++B)
      for (size_t O = 0; O < Source.Blocks[B].Ops.size(); ++O)
        Func.Blocks[B].Ops[O].PrologueSave |=
            Source.Blocks[B].Ops[O].PrologueSave;
  // Every dependency wave, and every later run's, queries the prepared
  // body's value readers.
  Prepared->ValueReads = valueReadsOf(Func);
  return Prepared;
}

namespace {

// Both int(void) and int(u32) exist, including a return to the latter in
// newer trees. The first joined straight-line step must replace X0 before
// any call or branch. Its reads are exactly the incoming bytes used before
// that write. No conclusion follows from a later call clobbering X0.
std::optional<SourceFunctionTypeHint>
hypInitProtectionSignature(const BinaryImage &Image, const LowFunc &Body) {
  if (Body.AnalysisOnly || !Body.hasCompleteLiftCoverage() ||
      !Body.UnsafeIndirectBranchAddresses.empty() || Body.Blocks.empty() ||
      Body.Blocks.front().StartAddr != Body.Entry ||
      !Body.Blocks.front().Preds.empty())
    return std::nullopt;
  const auto Effect = localRegisterEffect(Image, Body);
  if (Effect.Incomplete || Effect.UnknownEntryReads ||
      Effect.UnknownObservers || Effect.Blocks.empty() ||
      Effect.Blocks.front().Steps.empty())
    return std::nullopt;
  const auto &Prefix = Effect.Blocks.front().Steps.front();
  if (Prefix.Callee != InvalidVA || Prefix.UnknownCall ||
      Prefix.UnknownTailCall || Prefix.FixedArguments || Prefix.TailCallee ||
      Prefix.FixedTailCall || Prefix.Exits || !(Prefix.Kills & 1) ||
      llvm::any_of(llvm::ArrayRef(Prefix.Reads).slice(1, 7),
                   [](uint8_t Width) { return Width != 0; }))
    return std::nullopt;
  if (Prefix.Reads[0] == 4)
    return linuxKernelRoutineSignature(
        AArch64LinuxRoutineABI::KVMHypInitProtection);
  if (Prefix.Reads[0] == 0)
    return linuxKernelRoutineSignature(AArch64LinuxRoutineABI::IntFunction);
  return std::nullopt;
}

// Linux cpu_idle_poll has an int result, but when no caller uses it the
// compiler can omit the result entirely. Only restore the source width for
// the retained literal form. Every exit must supply its own proof; a trace
// call's residue or an unresolved join is not evidence for a result.
std::optional<SourceFunctionTypeHint>
idlePollLiteralResult(const LowFunc &Body) {
  if (Body.AnalysisOnly || !Body.hasCompleteLiftCoverage() ||
      !Body.UnsafeIndirectBranchAddresses.empty())
    return std::nullopt;
  size_t Exits = 0;
  for (const auto &Block : Body.Blocks)
    if (Block.Succs.empty()) {
      if (Block.Ops.empty() || Block.Ops.back().Opcode != NdOp::RETURN)
        return std::nullopt;
      ++Exits;
    }
  if (!Exits)
    return std::nullopt;
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  const auto Results = lowIntrinsicRegisterConstants(
      Body, NdVar::reg(TRI.IntReturnReg, TRI.PointerSize),
      [](const LowOp &Op) { return Op.Opcode == NdOp::RETURN; });
  if (Results.size() != Exits || !llvm::all_of(Results, [](const auto &R) {
        return llvm::isUInt<32>(R.second);
      }))
    return std::nullopt;
  return linuxKernelRoutineSignature(AArch64LinuxRoutineABI::IntFunction);
}

using SourceValueKey = std::tuple<int, int, int>;

SourceValueKey sourceValueKey(const MedVar &V) {
  return {static_cast<int>(V.Kind), V.Id, V.SSAVer};
}

/// The copy that names the value a register holds at entry.
bool namesEntryValue(const MedOp &Op) {
  return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
         Op.Output.Kind == MedVar::Reg && Op.Inputs[0] == Op.Output;
}

/// The argument positions of \p Func that its body never reads: the register
/// positions first, then the stack slots, as its callers number them.  A
/// convention that aligns a wide argument (PairAlignedWideArguments) leaves
/// the register or stack lane before it unused, and a caller stores nothing
/// there, so the position holds whatever earlier code left.
///
/// A position is unread when no operation, join or recovered call argument of
/// the body names its entry value, and nothing can take the value another
/// way.  A register position needs every call of the body to be one whose
/// arguments recovery lists, and the register to carry no result the function
/// could return unwritten.  A stack position needs every address the body
/// derives from the entry stack pointer to keep a known offset and to be used
/// only to address a load or store: a load from the incoming area reads its
/// slots, and an address that escapes, a tail call, which passes the incoming
/// area on, or a slot the function keeps as a mutable home ends the proof.
/// Variadic, source-bound and incompletely lifted bodies prove nothing.
std::set<unsigned> unreadArgumentPositions(const MedFunc &Func,
                                           const BinaryImage &Image,
                                           size_t &Work) {
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const IntegerArgumentLayout Layout =
      TRI.integerArgumentLayout(Image.abiFormat());
  const size_t Registers = Layout.Registers.size();
  if (Func.Blocks.empty() || !Func.Blocks.front().Preds.empty() ||
      Func.Blocks.front().StartAddr != Func.Entry ||
      !Func.CompleteLiftCoverage ||
      !Func.UnsafeIndirectBranchAddresses.empty() || Func.SkippedSSA ||
      Func.AnalysisOnly || Func.AnalystStackFrame || Func.SourceTypeHint ||
      Func.SourceParametersBound || Func.HasUnresolvedSEHFrame ||
      Func.EntryKind != StackEntryKind::Call || Func.IsVariadic ||
      Func.VaListDisplacement || Func.VaRegisterSaveArea ||
      !Func.IntegerArgumentRegisters.empty() ||
      !Func.FPParamScalarBytes.empty() || Func.ConsumesX87Argument ||
      Func.Params.empty() ||
      Func.Params.size() >
          static_cast<size_t>(limits::ir::kMaxSourceABIParameters) ||
      !Layout.SlotBytes)
    return {};
  // Position I is the Ith register of the layout, and past them a stack
  // slot.  A register placeholder (MedVar::Id below zero) is one the body's
  // own recovery found no read of; a promoted one is named by a call.
  std::set<unsigned> Unread;
  for (size_t I = 0; I < Func.Params.size(); ++I) {
    const MedVar &P = Func.Params[I];
    if (P.Kind != MedVar::Param ||
        (I < Registers
             ? P.RegOff != Layout.Registers[I]
             : P.RegOff != kNoParamReg || P.Id != static_cast<int>(I)))
      return {};
    if (I >= Registers || P.Id < 0)
      Unread.insert(static_cast<unsigned>(I));
  }
  const uint16_t Width = TRI.FullRegWidth;
  const auto overlaps = [](uint64_t A, uint64_t ABytes, uint64_t B,
                           uint64_t BBytes) {
    return A < B + BBytes && B < A + ABytes;
  };
  const auto charge = [&](size_t Cost) {
    if (Work < Cost) {
      Work = 0;
      return false;
    }
    Work -= Cost;
    return true;
  };

  // The values the body defines.  Any other register value is the one the
  // register holds at entry.
  std::set<SourceValueKey> Defined;
  std::map<int, const MedBlock *> Blocks;
  for (const MedBlock &Block : Func.Blocks) {
    if (!charge(1 + Block.Phis.size() + Block.Ops.size()) ||
        !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty() ||
        (&Block != &Func.Blocks.front() && Block.Preds.empty()) ||
        !Blocks.emplace(Block.Id, &Block).second)
      return {};
    // Another analysis root inside the body is an entry no caller of this
    // one passes arguments to.
    if (const auto Root = Func.ModuleAnalysisRoots.upper_bound(Block.StartAddr);
        (Root != Func.ModuleAnalysisRoots.end() && *Root < Block.EndAddr) ||
        (Func.ModuleAnalysisRoots.count(Block.StartAddr) &&
         Block.StartAddr != Func.Entry))
      return {};
    for (const PhiNode &Phi : Block.Phis) {
      if (Phi.ExceptionalEntry)
        return {};
      Defined.insert(sourceValueKey(Phi.Output));
    }
    for (const MedOp &Op : Block.Ops) {
      if (Op.Output.Size && !namesEntryValue(Op))
        Defined.insert(sourceValueKey(Op.Output));
      for (const MedVar &Aux : Op.IntrinsicOutputs)
        Defined.insert(sourceValueKey(Aux));
    }
  }
  // A call's implicit clobber is a definition too. A later PHI may
  // transport that word, but it cannot read the function's incoming
  // register through it. Partial preserves still carry the low prefix.
  for (const auto &Clobber : Func.CallClobbers)
    if (!Clobber.PreservedPrefixSize)
      Defined.insert(sourceValueKey(Clobber.Value));
  const auto entryRegister = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size && !Defined.count(sourceValueKey(V));
  };

  bool StackOpen = false;
  // A parameter variable can name its position by register or by id, and a
  // register's entry value names the register's position.
  const auto read = [&](const MedVar &V) {
    if (V.Kind == MedVar::Stack) {
      StackOpen = true;
    } else if (V.Kind == MedVar::Param) {
      for (size_t I = 0; I < Func.Params.size(); ++I) {
        const MedVar &P = Func.Params[I];
        if ((V.RegOff != kNoParamReg && P.RegOff == V.RegOff) ||
            (V.Id >= 0 && P.Id == V.Id) ||
            (V.Id >= 0 && static_cast<size_t>(V.Id) == I))
          Unread.erase(static_cast<unsigned>(I));
      }
    } else if (entryRegister(V)) {
      for (size_t I = 0; I < Registers && I < Func.Params.size(); ++I)
        if (overlaps(V.RegOff, V.Size, Layout.Registers[I], Width))
          Unread.erase(static_cast<unsigned>(I));
    }
  };

  // The calls whose arguments recovery lists: source lowering passes those
  // alone.  Any other call may take a register this function never set.
  std::set<std::pair<int, int>> ListedCalls;
  for (const MedCallInfo &Call : Func.CallInfos) {
    if (!charge(1 + Call.Args.size()))
      return {};
    for (const MedVar &Argument : Call.Args)
      read(Argument);
    if (!Call.IsIndirect)
      ListedCalls.emplace(Call.BlockId, Call.OpIdx);
  }
  bool RegistersOpen = false;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Incoming] : Phi.Args)
        read(Incoming);
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (namesEntryValue(Op))
        continue;
      for (uint8_t K = 0; K < Op.NumInputs; ++K)
        read(Op.Inputs[K]);
      const bool Call =
          Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
      if (Call ? Op.Opcode == NdOp::INDIR_CALL ||
                     !ListedCalls.count({Block.Id, static_cast<int>(I)})
               : endsCallArgumentSetup(Op, /*RegistersOnly=*/true))
        RegistersOpen = true;
      StackOpen |= Op.IsTailCall;
    }
  }
  for (const auto &[Position, Home] : Func.MutableStackParamHomes)
    if (Position >= 0)
      Unread.erase(static_cast<unsigned>(Position));

  // A result register returns the caller's value where the function never
  // writes it.  The entry block's write reaches every return.
  const bool NarrowResult = Func.MultiReturn.empty() && Func.ReturnType &&
                            Func.ReturnType->Size <= TRI.PointerSize;
  const auto writtenAtEntry = [&](uint64_t Register) {
    return llvm::any_of(Func.Blocks.front().Ops, [&](const MedOp &Op) {
      return Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL &&
             Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
             !namesEntryValue(Op) && Op.Output.RegOff <= Register &&
             Register + Width <= Op.Output.RegOff + Op.Output.Size;
    });
  };
  for (size_t I = 0; I < Registers && I < Func.Params.size(); ++I) {
    const uint64_t Register = Layout.Registers[I];
    const bool Result =
        TRI.isReturnReg(Register) ||
        llvm::is_contained(TRI.IntReturnRegs, Register) ||
        llvm::any_of(Func.MultiReturn, [&](const MedReturnReg &Field) {
          return overlaps(Field.RegOff, Field.Size, Register, Width);
        });
    // A narrow return still exposes its primary register. A full write
    // in the entry block kills that incoming value on every return path.
    if (RegistersOpen ||
        (Result && (Register == TRI.IntReturnReg || !NarrowResult) &&
         !writtenAtEntry(Register)))
      Unread.erase(static_cast<unsigned>(I));
  }

  // The stack positions.  Frame holds every value derived from the entry
  // stack pointer with its offset from it, or none once paths disagree or an
  // operation other than a copy or a constant displacement computes it.
  if (Func.Params.size() <= Registers)
    return Unread;
  const auto dropStack = [&] {
    Unread.erase(Unread.lower_bound(static_cast<unsigned>(Registers)),
                 Unread.end());
    return Unread;
  };
  if (StackOpen)
    return dropStack();
  std::map<SourceValueKey, std::optional<int64_t>> Frame;
  const auto frameOffset =
      [&](const MedVar &V) -> std::optional<std::optional<int64_t>> {
    if (V.isConst() || !V.Size)
      return std::nullopt;
    if (entryRegister(V))
      return TRI.isStackPointer(V.RegOff)
                 ? std::optional<std::optional<int64_t>>(
                       std::optional<int64_t>(0))
                 : std::nullopt;
    const auto At = Frame.find(sourceValueKey(V));
    return At == Frame.end()
               ? std::nullopt
               : std::optional<std::optional<int64_t>>(At->second);
  };
  const auto derive = [&](const MedVar &Output, std::optional<int64_t> Offset) {
    auto [At, Added] = Frame.emplace(sourceValueKey(Output), Offset);
    if (Added)
      return true;
    if (At->second == Offset || !At->second)
      return false;
    At->second.reset();
    return true;
  };
  const auto displaced = [&](const MedOp &Op) -> std::optional<int64_t> {
    // The offset the operation gives its output, when it moves a frame
    // address by a constant.
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
        Op.Inputs[0].Size == Op.Output.Size)
      if (const auto Base = frameOffset(Op.Inputs[0]); Base && *Base)
        return **Base;
    if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
        Op.NumInputs == 2 && Op.Output.Size == TRI.PointerSize) {
      const bool Swapped = Op.Opcode == NdOp::INT_ADD && Op.Inputs[0].isConst();
      const MedVar &Address = Op.Inputs[Swapped ? 1 : 0];
      const MedVar &Constant = Op.Inputs[Swapped ? 0 : 1];
      if (const auto Base = frameOffset(Address);
          Base && *Base && Constant.isConst() && Constant.Size &&
          Constant.Size <= sizeof(uint64_t) &&
          Address.Size == TRI.PointerSize) {
        const int64_t Value =
            llvm::SignExtend64(Constant.ConstVal, Constant.Size * 8u);
        return Op.Opcode == NdOp::INT_ADD ? **Base + Value : **Base - Value;
      }
    }
    return std::nullopt;
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const MedBlock &Block : Func.Blocks) {
      if (!charge(1 + Block.Phis.size() + Block.Ops.size()))
        return dropStack();
      for (const PhiNode &Phi : Block.Phis) {
        bool Derived = false, Agree = true;
        std::optional<int64_t> Common;
        for (const auto &[Pred, Incoming] : Phi.Args) {
          const auto Offset = frameOffset(Incoming);
          if (!Offset) {
            Agree = false;
            continue;
          }
          Agree &= *Offset && (!Derived || Common == *Offset);
          Common = *Offset;
          Derived = true;
        }
        if (Derived)
          Changed |=
              derive(Phi.Output, Agree ? Common : std::optional<int64_t>());
      }
      for (const MedOp &Op : Block.Ops) {
        // A load yields what its slot holds, and no frame address is ever
        // stored: the check below ends the proof at such a store.
        if (namesEntryValue(Op) || !Op.Output.Size || Op.Opcode == NdOp::LOAD)
          continue;
        bool Derived = false;
        for (uint8_t K = 0; K < Op.NumInputs; ++K)
          Derived |= frameOffset(Op.Inputs[K]).has_value();
        if (Derived)
          Changed |= derive(Op.Output, displaced(Op));
        for (const MedVar &Aux : Op.IntrinsicOutputs)
          if (Derived)
            Changed |= derive(Aux, std::nullopt);
      }
    }
  }
  // An argument or result register that holds a frame address may pass it
  // to a callee or to the caller.
  for (const auto &[Key, Offset] : Frame)
    if (!Offset)
      return dropStack();
  const auto mayLeave = [&](const MedVar &V) {
    if (V.Kind != MedVar::Reg || !frameOffset(V))
      return false;
    return TRI.isReturnReg(V.RegOff) ||
           llvm::any_of(Layout.Registers, [&](uint64_t Register) {
             return overlaps(V.RegOff, V.Size, Register, Width);
           });
  };
  for (const MedCallInfo &Call : Func.CallInfos)
    for (const MedVar &Argument : Call.Args)
      if (frameOffset(Argument))
        return dropStack();
  const int64_t First = Layout.EntryStackBase;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      if (mayLeave(Phi.Output))
        return dropStack();
    for (const MedOp &Op : Block.Ops) {
      if (namesEntryValue(Op))
        continue;
      if (mayLeave(Op.Output))
        return dropStack();
      const bool Memory =
          (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          Op.MemoryOrdering == NdMemoryOrdering::None;
      for (uint8_t K = 0; K < Op.NumInputs; ++K) {
        const auto Offset = frameOffset(Op.Inputs[K]);
        if (!Offset)
          continue;
        if (Memory && K == 0) {
          if (Op.Opcode == NdOp::STORE)
            continue;
          // A load reads every incoming slot it overlaps.
          const int64_t Begin = **Offset;
          const int64_t End = Begin + std::max<int64_t>(Op.Output.Size, 1);
          for (size_t I = Registers; I < Func.Params.size(); ++I) {
            const int64_t Slot =
                First + static_cast<int64_t>(I - Registers) * Layout.SlotBytes;
            if (Begin < Slot + Layout.SlotBytes && Slot < End)
              Unread.erase(static_cast<unsigned>(I));
          }
          // Past the last parameter the caller's frame begins.
          if (End >
              First + static_cast<int64_t>(Func.Params.size() - Registers) *
                          Layout.SlotBytes)
            return dropStack();
          continue;
        }
        // Moving the address keeps it; any other use lets it escape.
        if (!displaced(Op))
          return dropStack();
      }
    }
  }
  return Unread;
}

/// Whether \p V may hold a value \p Func does not determine at a call: an
/// unspecified value, what an earlier call left in a register, a register's
/// entry value where no parameter arrives in it, or a join or copy of one.
class UndeterminedCallValues {
public:
  explicit UndeterminedCallValues(const MedFunc &Func) : Func(Func) {}

  bool contains(const MedVar &V, size_t &Work) {
    Seen.clear();
    return visit(V, Work);
  }

private:
  void index() {
    if (Built)
      return;
    Built = true;
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        Joins.emplace(sourceValueKey(Phi.Output), &Phi);
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Size && !namesEntryValue(Op))
          Definitions.emplace(sourceValueKey(Op.Output), &Op);
    }
    for (const MedCallClobber &Clobber : Func.CallClobbers)
      Clobbers.insert(sourceValueKey(Clobber.Value));
  }

  bool visit(const MedVar &V, size_t &Work) {
    if (V.Kind == MedVar::Unspecified)
      return true;
    if ((V.Kind != MedVar::Reg && V.Kind != MedVar::Temp) || !V.Size)
      return false;
    index();
    // An exhausted budget or a join already on the path adds nothing: the
    // argument then keeps the value it has.
    if (!Work || !Seen.insert(sourceValueKey(V)).second)
      return false;
    --Work;
    if (Clobbers.count(sourceValueKey(V)))
      return true;
    if (const auto Join = Joins.find(sourceValueKey(V)); Join != Joins.end()) {
      if (Join->second->ExceptionalEntry &&
          visit(*Join->second->ExceptionalEntry, Work))
        return true;
      return llvm::any_of(Join->second->Args, [&](const auto &Incoming) {
        return visit(Incoming.second, Work);
      });
    }
    if (const auto Definition = Definitions.find(sourceValueKey(V));
        Definition != Definitions.end()) {
      const MedOp &Op = *Definition->second;
      return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
             Op.Inputs[0].Size == V.Size && visit(Op.Inputs[0], Work);
    }
    // No definition: the register's entry value, which is a parameter's
    // where the function has one the body reads there.
    return V.Kind == MedVar::Reg &&
           llvm::none_of(Func.Params, [&](const MedVar &P) {
             return P.RegOff == V.RegOff && P.Id >= 0;
           });
  }

  const MedFunc &Func;
  bool Built = false;
  std::map<SourceValueKey, const PhiNode *> Joins;
  std::map<SourceValueKey, const MedOp *> Definitions;
  std::set<SourceValueKey> Clobbers;
  std::set<SourceValueKey> Seen;
};

/// The arguments of \p Func's direct calls that pass a value the function
/// does not determine in a position the callee's body never reads
/// (unreadArgumentPositions), appended to \p Unobserved.  Such a value has no
/// reader, so the source need not evaluate it only to fail: the caller of
/// this passes zero there, where an argument it determines follows: the
/// undetermined values that end a list are dropped as before.  A value the
/// function determines stays, as does every position the callee may read; the
/// callee keeps its parameters.
void collectUnobservedArguments(
    MedFunc &Func, const std::map<va_t, const MedFunc *> &Callees,
    const BinaryImage &Image, const std::map<va_t, va_t> &ArgumentSources,
    std::map<va_t, std::set<unsigned>> &Unread,
    std::vector<std::pair<MedCallInfo *, size_t>> &Unobserved,
    std::map<const MedFunc *, std::vector<MedCallInfo *>> &ScalarTails) {
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const size_t Registers =
      TRI.integerArgumentLayout(Image.abiFormat()).Registers.size();
  std::optional<UndeterminedCallValues> Undetermined;
  std::optional<std::map<int, const MedBlock *>> Blocks;
  size_t Work = limits::ir::kSourceEntrySpillWork;
  for (MedCallInfo &Call : Func.CallInfos) {
    if (Call.IsIndirect || Call.SourceCallHint ||
        Call.ArgumentsInCalleeRegisterOrder || Call.ArgumentsFromPrototype ||
        Call.FloatingRegisterArgCount > 0 || Call.BlockId < 0 || Call.OpIdx < 0)
      continue;
    // A linked ARM call can name a PLT stub for the image's own routine.
    // Use the same binding as argument recovery, but still check the call
    // instruction against the actual target below.
    const va_t Entry =
        Image.Arch == Arch::ARM && Image.isELF()
            ? importOwnRoutine(Image, &ArgumentSources, Call.TargetAddr)
                  .value_or(Call.TargetAddr)
            : Call.TargetAddr;
    const auto Callee = Callees.find(Entry);
    if (Callee == Callees.end() ||
        Callee->second->Params.size() != Call.Args.size() ||
        Call.IntegerRegisterArgCount !=
            static_cast<int>(std::min(Registers, Call.Args.size())))
      continue;
    const MedFunc &Body = *Callee->second;
    // The recovered call still names this callee, and its caller reads no
    // more result bytes than the callee returns: a register the callee left
    // as it was passed would otherwise have a reader after the call.
    std::optional<bool> Bound;
    const auto bound = [&] {
      if (!Blocks) {
        Blocks.emplace();
        for (const MedBlock &Block : Func.Blocks)
          Blocks->emplace(Block.Id, &Block);
      }
      const auto Block = Blocks->find(Call.BlockId);
      if (Block == Blocks->end() ||
          static_cast<size_t>(Call.OpIdx) >= Block->second->Ops.size())
        return false;
      const MedOp &Op = Block->second->Ops[static_cast<size_t>(Call.OpIdx)];
      return Op.Opcode == NdOp::CALL && Op.NumInputs &&
             Op.Inputs[0].isConst() &&
             Op.Inputs[0].ConstVal == Call.TargetAddr && !Op.SourceCallHint &&
             (!Body.MultiReturn.empty() ||
              Op.Output.Size <= std::max<uint16_t>(Body.ReturnType
                                                       ? Body.ReturnType->Size
                                                       : TRI.PointerSize,
                                                   TRI.PointerSize));
    };
    // Only a position an argument follows needs a value: the source drops
    // the undetermined values that end a call's list, and a zero among them
    // would print an argument the program never passed.
    std::vector<size_t> Candidates;
    std::optional<size_t> LastDetermined;
    for (size_t P = 0; P < Call.Args.size(); ++P) {
      const MedVar &Argument = Call.Args[P];
      // A constant or a parameter is determined.
      if (Argument.isConst() || Argument.Kind == MedVar::Param) {
        LastDetermined = P;
        continue;
      }
      if (!Undetermined)
        Undetermined.emplace(Func);
      if (!Undetermined->contains(Argument, Work)) {
        LastDetermined = P;
        continue;
      }
      // A skipped ARM load can carry the old second parameter straight
      // through a scalar return. Check both sides of the physical tail
      // transfer before asking whether the callee ever consumes that word.
      if (P == 1 && Image.Arch == Arch::ARM && Image.isELF() &&
          Call.Args.size() == 2 && Argument.Kind == MedVar::Reg &&
          Argument.Size == sizeof(uint32_t) &&
          Argument.RegOff == TRI.IntReturnReg2 && Func.MultiReturn.empty() &&
          Func.ReturnType && Func.ReturnType->Size == sizeof(uint32_t) &&
          Call.TargetAddr == Entry && !Image.functionHasBytePatch(Entry) &&
          bound()) {
        const auto &Op = Blocks->at(Call.BlockId)->Ops[Call.OpIdx];
        if (Op.IsTailCall && Op.NumInputs == 1 &&
            Op.Output.Size <= sizeof(uint32_t))
          ScalarTails[&Body].push_back(&Call);
      }
      // A register the callee's own recovery found a read of is no
      // candidate.
      if (P < Registers && Body.Params[P].Id >= 0)
        continue;
      if (!Bound)
        Bound = bound();
      if (!*Bound)
        break;
      auto [Proof, Missing] = Unread.try_emplace(Entry);
      if (Missing) {
        size_t ProofWork = limits::ir::kSourceEntrySpillWork;
        Proof->second = unreadArgumentPositions(Body, Image, ProofWork);
      }
      if (Proof->second.count(static_cast<unsigned>(P)))
        Candidates.push_back(P);
    }
    for (const size_t P : Candidates)
      if (LastDetermined && P < *LastDetermined)
        Unobserved.emplace_back(&Call, P);
  }
}

/// Finds the bytes of each frame that hold objects, once nothing changes the
/// bodies and their calls any more.
void settleObjectRegions(
    const BinaryImage &Image, PipelineResult &Result,
    const std::map<va_t, llvm::ArrayRef<LowBlock>> &Originals,
    std::map<va_t, const MedFunc *> Callees) {
  markProbingLoads(Result.MedFuncs, Image);
  const auto CallbackReads = callbackFrameReads(Result.MedFuncs, Image);
  std::vector<uint64_t> Weights(Result.MedFuncs.size(), 1);
  for (size_t I = 0; I < Result.MedFuncs.size(); ++I)
    for (const auto &Block : Result.MedFuncs[I].Blocks)
      Weights[I] += Block.Ops.size();
  // Classify calls while the bodies they read are still immutable. Each
  // worker writes only its caller's summary. Settling even a single body
  // may rewrite a load another caller still needs to see.
  std::vector<std::vector<FrameBorrow>> Borrows;
  if (Image.Arch == Arch::X64 && Image.abiFormat() == BinaryFormat::COFF) {
    if (Result.OmittedCallees)
      for (const auto &Body : Result.OmittedCallees->FrameBorrowers)
        Callees.try_emplace(Body->Entry, Body.get());
    Borrows.resize(Result.MedFuncs.size());
    parallelForEachWeighted(Weights, [&](auto Claim, size_t N) {
      for (size_t I; (I = Claim()) < N;)
        Borrows[I] = collectFrameBorrows(Result.MedFuncs[I], Image, Callees);
    });
  }
  parallelForEachWeighted(Weights, [&](auto Claim, size_t N) {
    for (size_t I; (I = Claim()) < N;) {
      MedFunc &Func = Result.MedFuncs[I];
      const auto Original = Originals.find(Func.Entry);
      Func.ObjectRegions = settleFrameRegions(
          Func,
          Original == Originals.end() ? llvm::ArrayRef<LowBlock>()
                                      : Original->second,
          Image, CallbackReads,
          Borrows.empty() ? llvm::ArrayRef<FrameBorrow>()
                          : llvm::ArrayRef<FrameBorrow>(Borrows[I]),
          Result.CallUserPrototypes.get());
    }
  });
}

/// A specialized kernel routine can still take its out-pointer in e.g. X4
/// although neither X2 nor X3 is read on this build. Demand a proof only
/// for a physical BL with an explicit hole before a determined argument.
/// The callee need not be among the functions selected for decompilation.
void settleSparseKernelCalls(
    const BinaryImage &Image, PipelineResult &Result,
    llvm::ArrayRef<LowFunc> Originals,
    const std::map<va_t, llvm::ArrayRef<LowBlock>> &OriginalBlocks) {
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto Eligible = [&](va_t Entry) {
    return !Result.CallUserPrototypes.get().contains(Entry) &&
           !Result.callArgumentSources().contains(Entry) &&
           !Image.functionHasBytePatch(Entry);
  };
  using Slot = std::pair<MedVar *, GPRFamilyMask>;
  std::map<va_t, llvm::SmallVector<Slot, 2>> Pending;
  for (MedFunc &F : Result.MedFuncs) {
    if (F.SkippedSSA || F.CallInfos.empty())
      continue;
    std::optional<UndeterminedCallValues> Values;
    std::set<SourceCallOccurrenceKey> Transfers;
    llvm::SmallDenseMap<int, const MedBlock *, 8> Blocks;
    size_t Work = limits::ir::kSourceEntrySpillWork;
    for (auto &Call : F.CallInfos) {
      const auto N = Call.Args.size();
      if (N < 4 || N > 8 || Call.IsIndirect || Call.SourceCallHint ||
          Call.ArgumentsFromPrototype || Call.ArgumentsInCalleeRegisterOrder ||
          Call.IntegerRegisterArgCount < static_cast<int>(N) ||
          Call.FloatingRegisterArgCount > 0 || Call.VarArgFixedCount >= 0 ||
          !Call.StackArgumentOffsets.empty() || Call.BlockId < 0 ||
          Call.OpIdx < 0)
        continue;
      // X0-X1 can also carry implicit results. A missing suffix is not
      // evidence of a slot: leave arity to the ordinary call recovery.
      auto Middle = llvm::ArrayRef(Call.Args).drop_front(2).drop_back();
      if (!llvm::any_of(
              Middle,
              [](const MedVar &V) { return V.Kind == MedVar::Unspecified; }) ||
          Result.CallPrototypeArguments.get().contains(Call.TargetAddr) ||
          !Eligible(Call.TargetAddr))
        continue;
      if (!Values) {
        auto Low = OriginalBlocks.find(F.Entry);
        if (Low == OriginalBlocks.end())
          break;
        for (const auto &B : Low->second)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::CALL)
              if (auto Site = sourceCallOccurrenceKey(Op, Image.Arch))
                Transfers.insert(*Site);
        for (const auto &B : F.Blocks)
          Blocks.try_emplace(B.Id, &B);
        Values.emplace(F);
      }
      const MedBlock *B = Blocks.lookup(Call.BlockId);
      if (!B || static_cast<size_t>(Call.OpIdx) >= B->Ops.size())
        continue;
      const MedOp &Op = B->Ops[Call.OpIdx];
      if (Op.Opcode != NdOp::CALL || Op.IsTailCall || Op.SourceCallHint ||
          !Op.NumInputs || !Op.Inputs[0].isConst() ||
          Op.Inputs[0].ConstVal != Call.TargetAddr ||
          !Transfers.contains(
              {Op.Addr, Op.OriginSeq, NdOp::CALL, Call.TargetAddr}) ||
          Values->contains(Call.Args.back(), Work) || !Work)
        continue;
      for (size_t I = 2; I + 1 < N; ++I)
        if (Values->contains(Call.Args[I], Work))
          Pending[Call.TargetAddr].emplace_back(&Call.Args[I],
                                                GPRFamilyMask{1} << I);
    }
  }
  if (Pending.empty())
    return;

  // Visit each distinct target once per wave. Keep only masks between
  // waves: a bounded lift of an omitted body expires after its visit.
  std::map<va_t, const LowFunc *> Selected;
  for (const LowFunc &F : Originals)
    Selected.try_emplace(F.Entry, &F);
  const auto Visit = [&](const auto &Entries, auto Inspect) {
    llvm::SmallVector<va_t, 4> Missing;
    for (va_t Entry : Entries)
      if (const auto It = Selected.find(Entry); It != Selected.end()) {
        if (!It->second->AnalysisOnly)
          Inspect(*It->second);
      } else
        Missing.push_back(Entry);
    if (!Missing.empty())
      visitOmittedCallSignatureBodies(Image, Result, Missing, Inspect);
  };

  // An early call can precede the first local writes to the missing
  // registers. Follow one level only. A contract restricts observations,
  // never kills: even after a no-argument call the body can read X2/X3.
  std::map<va_t, GPRFamilyMask> Fixed;
  const auto Inputs = [&](const LowFunc &F) {
    std::optional<va_t> First;
    for (const LowBlock &B : F.Blocks)
      for (const LowOp &Op : B.Ops) {
        if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
          continue;
        va_t Target = Op.Inputs[0].Offset;
        if (!Eligible(Target))
          continue;
        if (const auto It = Kernel.RoutineABIs.find(Target);
            It != Kernel.RoutineABIs.end() &&
            (It->second == AArch64LinuxRoutineABI::VoidFunction ||
             It->second == AArch64LinuxRoutineABI::NoReturnVoidFunction))
          Fixed.try_emplace(Target, 0);
        else if (!First && &B == &F.Blocks.front())
          First = Target;
      }
    return First;
  };
  const auto Apply = [&](const LowFunc &F) {
    auto Mask = unreadAArch64Arguments(Image, F, Fixed);
    bool Missing = false;
    for (const auto &[Arg, Bit] : Pending.at(F.Entry)) {
      if (Mask & Bit)
        *Arg =
            MedVar::makeConst(0, Arg->Size, ConstantAddressProvenance::Scalar);
      else
        Missing = true;
    }
    return Missing;
  };
  std::set<va_t> Helpers;
  llvm::SmallVector<va_t, 4> Retry;
  Visit(llvm::make_first_range(Pending), [&](const LowFunc &F) {
    auto First = Inputs(F);
    if (Apply(F) && First &&
        Helpers.size() <
            limits::pipeline::kPipelineCallAbiMaxTransitiveCalleeReads) {
      Helpers.insert(*First);
      Retry.push_back(F.Entry);
    }
  });
  std::map<va_t, GPRFamilyMask> Proven;
  Visit(Helpers, [&](const LowFunc &F) {
    Inputs(F);
    if (auto Unread = unreadAArch64Arguments(Image, F, Fixed))
      Proven.emplace(F.Entry, ~Unread);
  });
  if (!Proven.empty()) {
    Fixed.merge(Proven);
    Visit(Retry, [&](const LowFunc &F) { Apply(F); });
  }
}

} // namespace

void prepareRecoveredSourceStackAccesses(const BinaryImage &Image,
                                         PipelineResult &Result,
                                         llvm::ArrayRef<LowFunc> Originals) {
  const bool HasCallerBatch =
      Image.Arch == Arch::X64 && Image.abiFormat() == BinaryFormat::COFF;
  if (!HasCallerBatch &&
      getTargetRegInfo(Image.Arch).PointerSize >= sizeof(uint64_t)) {
    std::vector<uint64_t> Weights(Result.MedFuncs.size(), 1);
    for (size_t I = 0; I < Result.MedFuncs.size(); ++I)
      for (const auto &Block : Result.MedFuncs[I].Blocks)
        Weights[I] += Block.Ops.size();
    // Other source ABIs have no call-input batch below. Each worker owns only
    // its selected body.
    parallelForEachWeighted(Weights, [&](auto Claim, size_t N) {
      for (size_t I; (I = Claim()) < N;)
        markSettledSourceStackSpills(Result.MedFuncs[I], Image.Arch,
                                     Image.abiFormat(), &Image);
    });
  }
  std::map<va_t, const MedFunc *> Callees;
  std::set<va_t> Complete;
  std::map<va_t, llvm::ArrayRef<LowBlock>> OriginalBlocks;
  for (const LowFunc &Func : Originals)
    if (Func.hasCompleteLiftCoverage() &&
        Func.UnsafeIndirectBranchAddresses.empty()) {
      Complete.insert(Func.Entry);
      if (!Func.Blocks.empty() && Func.Blocks.front().StartAddr == Func.Entry &&
          Func.Blocks.front().Preds.empty())
        OriginalBlocks.emplace(Func.Entry, Func.Blocks);
    }
  if (Result.OmittedCallees)
    for (const auto &[Entry, Blocks] :
         Result.OmittedCallees->SourceOriginalBlocks)
      if (Blocks)
        OriginalBlocks.try_emplace(Entry, *Blocks);
  for (const MedFunc &Func : Result.MedFuncs)
    if (Complete.count(Func.Entry))
      Callees.emplace(Func.Entry, &Func);
  if (Result.OmittedCallees)
    for (const auto &Func : Result.OmittedCallees->Bodies)
      Callees.try_emplace(Func->Entry, Func.get());
  for (MedFunc &Func : Result.MedFuncs) {
    if (Complete.count(Func.Entry)) {
      markUnobservedBorrowedFrameStores(Func, Image.Arch, Image.abiFormat(),
                                        Callees);
      markCalleeSavesNoCalleeReads(Func, Image.Arch, Image.abiFormat(), Callees,
                                   &Image);
      recoverSpilledTransferCounts(Func, Image,
                                   Result.CallUserPrototypes.get());
      markUnreadStackArgumentStores(Func, Image,
                                    Result.CallUserPrototypes.get());
    }
    markUndefinedScratchStores(Func, Image.Arch, Image.abiFormat(),
                               Result.UnreadHomeSpills.get());
    if (Image.Arch == Arch::X86 && Image.abiFormat() == BinaryFormat::COFF)
      markRegistrationFilterSaves(Func);
    markKeptRegisterSpills(Func, Image.Arch, Image.abiFormat(), &Image);
    // A specialized-away register must not shift later arguments. Keep the
    // position of lockdep's nested flag before the return address, or the
    // preferred NUMA node before the nodemask. Never replace a supplied word.
    if (Image.AArch64LinuxKernel && !Result.CallUnreadGPRs.get().empty()) {
      std::optional<UndeterminedCallValues> Values;
      size_t Work = limits::ir::kSourceEntrySpillWork;
      for (auto &Call : Func.CallInfos) {
        // Args may have been trimmed after the register-bank estimate.
        if (Call.IsIndirect || Call.SourceCallHint ||
            (Call.Args.size() != 3 && Call.Args.size() != 4) ||
            Call.IntegerRegisterArgCount < static_cast<int>(Call.Args.size()) ||
            Call.FloatingRegisterArgCount > 0 ||
            !Call.StackArgumentOffsets.empty() || Call.ArgumentsFromPrototype ||
            Call.ArgumentsInCalleeRegisterOrder)
          continue;
        const unsigned Position = Call.Args.size() - 2;
        const auto Proof = Result.CallUnreadGPRs.find(Call.TargetAddr);
        if (Proof == Result.CallUnreadGPRs.end() ||
            !(Proof->second & (GPRFamilyMask{1} << Position)))
          continue;
        const auto &ABIs = Image.AArch64LinuxKernel->RoutineABIs;
        const auto Expected = Position == 1
                                  ? AArch64LinuxRoutineABI::LockRelease
                                  : AArch64LinuxRoutineABI::NodePageAllocation;
        if (const auto It = ABIs.find(Call.TargetAddr);
            It == ABIs.end() || It->second != Expected)
          continue;
        if (!Values)
          Values.emplace(Func);
        MedVar &Argument = Call.Args[Position];
        if (Values->contains(Argument, Work))
          Argument = MedVar::makeConst(0, Argument.Size,
                                       ConstantAddressProvenance::Scalar);
      }
    }
  }
  if (Image.Arch == Arch::AArch64 && Image.AArch64LinuxKernel &&
      !Image.IsRelocatable)
    settleSparseKernelCalls(Image, Result, Originals, OriginalBlocks);
  // A pair-aligned wide argument leaves the lane before it unset.  Where a
  // callee's body never reads such a position, its callers pass zero there
  // instead of the value no one determined.  Every proof reads the bodies as
  // call recovery left them: the replacements follow all of them, so the
  // order of the functions changes no result.
  if (const CallArgumentConvention *Convention =
          callArgumentConvention(Image.Arch, Image.abiFormat());
      Convention && Convention->PairAlignedWideArguments &&
      Convention->ArgumentsFromCallSetup) {
    std::map<va_t, std::set<unsigned>> Unread;
    std::vector<std::pair<MedCallInfo *, size_t>> Unobserved;
    std::map<const MedFunc *, std::vector<MedCallInfo *>> ScalarTails;
    for (MedFunc &Func : Result.MedFuncs)
      collectUnobservedArguments(Func, Callees, Image,
                                 Result.callArgumentSources(), Unread,
                                 Unobserved, ScalarTails);
    if (!ScalarTails.empty())
      for (MedFunc &Body : Result.MedFuncs)
        if (auto It = ScalarTails.find(&Body);
            It != ScalarTails.end() && armSourceSecondArgumentUnread(Body))
          for (auto *Call : It->second)
            Unobserved.emplace_back(Call, 1);
    for (const auto &[Call, Position] : Unobserved)
      Call->Args[Position] = MedVar::makeConst(
          0, Call->Args[Position].Size, ConstantAddressProvenance::Scalar);
  }
  med_calling_conv_detail::settleARMSourceSpills(Image, Result.MedFuncs,
                                                 Callees, Originals);
  med_calling_conv_detail::exposeARMHandlerInputs(Image, Result.MedFuncs);
  if (Image.Arch == Arch::X86 && Image.Format == BinaryFormat::COFF)
    for (auto &F : Result.MedFuncs)
      settleWindowsStartupCalls(Image, F, Complete);
  med_calling_conv_detail::settleI386OnexitInputs(Image, Result.MedFuncs);
  if (Image.Arch == Arch::X64 && Image.X86LinuxSites &&
      !Image.X86LinuxSites->Loggers.empty())
    for (auto &F : Result.MedFuncs) {
      pipeline_detail::projectSelectedLogFormats(Image, F);
      recoverX64LinuxVaList(F, Image);
    }
  if (!HasCallerBatch) {
    settleObjectRegions(Image, Result, OriginalBlocks, std::move(Callees));
    return;
  }
  // What preparation reads of each callee it may follow: kept with the
  // memo's conversion of an omitted body, else read here once.
  OmittedCalleeMemo *Memo = Result.CalleeSignatureMemo.get();
  std::map<va_t, SourceStackScan> OwnScans;
  const auto ScanOf = [&](va_t Entry,
                          const MedFunc &Func) -> const SourceStackScan & {
    if (Memo && !Complete.count(Entry))
      if (const auto *Kept = Memo->conversionOf(Func);
          Kept && Kept->SourceStack)
        return *Kept->SourceStack;
    auto [At, Added] = OwnScans.try_emplace(Entry);
    if (Added)
      At->second = sourceStackScanOf(Func, Image);
    return At->second;
  };
  std::set<va_t> Referenced;
  std::vector<va_t> Pending;
  const auto Reference = [&](va_t Target) {
    if (!Result.CallPrototypeArguments.count(Target) &&
        !Result.CallUserPrototypes.count(Target) &&
        Referenced.insert(Target).second)
      Pending.push_back(Target);
  };
  for (const auto &Func : Result.MedFuncs)
    for (const auto &Call : Func.CallInfos)
      if (!Call.IsIndirect && !Call.SourceCallHint &&
          !Call.ArgumentsInCalleeRegisterOrder)
        Reference(Call.TargetAddr);
  // Follow only bodies already admitted by the bounded signature reader.
  // Reading a callee's source inputs never starts an unbounded image walk.
  for (size_t I = 0; I < Pending.size(); ++I)
    if (const auto At = Callees.find(Pending[I]); At != Callees.end())
      for (const va_t Target : ScanOf(At->first, *At->second).Calls)
        Reference(Target);
  std::vector<const MedFunc *> Sources;
  std::vector<uint64_t> Weights;
  for (const auto &[Entry, Func] : Callees) {
    if (!Referenced.count(Entry))
      continue;
    if (const SourceStackScan &Scan = ScanOf(Entry, *Func); Scan.Candidate) {
      Sources.push_back(Func);
      Weights.push_back(Scan.Weight);
    }
  }
  // Cached bodies are immutable. Prepare each candidate once; independent
  // functions and each dependency wave run in weighted parallel batches. An
  // omitted callee's preparation reads only its kept body and the image, so
  // the memo keeps it with that conversion for every later run.
  using PreparedSource = OmittedCalleeMemo::Conversion::PreparedSource;
  std::vector<OmittedCalleeMemo::Conversion *> Kept(Sources.size(), nullptr);
  std::vector<std::shared_ptr<PreparedSource>> Prepared(Sources.size());
  std::vector<const std::set<const MedOp *> *> OverwrittenSpills(Sources.size(),
                                                                 nullptr);
  std::vector<uint64_t> PrepareWeights(Sources.size(), 0);
  for (size_t I = 0; I < Sources.size(); ++I) {
    if (Memo && !Complete.count(Sources[I]->Entry))
      Kept[I] = Memo->conversionOf(*Sources[I]);
    if (Kept[I] && Kept[I]->Prepared) {
      Sources[I] = &Kept[I]->Prepared->Body;
      OverwrittenSpills[I] = &Kept[I]->Prepared->OverwrittenSpills;
    } else {
      PrepareWeights[I] = Weights[I];
    }
  }
  parallelForEachWeighted(PrepareWeights, [&](auto Claim, size_t N) {
    for (size_t I; (I = Claim()) < N;) {
      if (OverwrittenSpills[I])
        continue;
      const auto &Source = *Sources[I];
      Prepared[I] = prepareSourceStackBody(Source, Image,
                                           Complete.count(Source.Entry) != 0);
      Sources[I] = &Prepared[I]->Body;
    }
  });
  std::vector<const MedValueReads *> ValueReads(Sources.size(), nullptr);
  for (size_t I = 0; I < Sources.size(); ++I) {
    if (Prepared[I]) {
      OverwrittenSpills[I] = &Prepared[I]->OverwrittenSpills;
      ValueReads[I] = Prepared[I]->ValueReads.get();
      if (Kept[I])
        Memo->keepPrepared(*Kept[I], Prepared[I]);
    } else if (Kept[I] && Kept[I]->Prepared) {
      ValueReads[I] = Kept[I]->Prepared->ValueReads.get();
    }
  }
  std::map<va_t, std::set<size_t>> Callers;
  for (size_t I = 0; I < Sources.size(); ++I)
    for (const auto &Block : Sources[I]->Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
          Callers[Op.Inputs[0].ConstVal].insert(I);
  std::vector<size_t> Work;
  for (size_t I = 0; I < Sources.size(); ++I)
    Work.push_back(I);
  std::vector<size_t> Remaining(Sources.size(),
                                limits::ir::kSourceEntrySpillWork);
  SourceCalleeParameterReads Facts;
  SourceCalleeParameterOverwrites Overwrites;
  // The callees whose declarations bound their arguments, asked of each
  // callee a query meets rather than listed for the image's declarations:
  // prototypes, the integer signatures omitted callees read, and the
  // imports below, less those a variadic signature leaves open.
  const auto Declared = [&](va_t Target) {
    if (Result.CallEntryVariadicArguments.count(Target) ||
        (Result.OmittedCalleeVariadicArguments &&
         Result.OmittedCalleeVariadicArguments->count(Target)))
      return false;
    if (Result.CallPrototypeArguments.count(Target) ||
        (Result.OmittedCalleeIntegerArguments &&
         Result.OmittedCalleeIntegerArguments->count(Target)))
      return true;
    // Fixed import arity tables also own native stack bounds, without
    // needing a complete typed source prototype. An import rebound to an
    // image routine must use that routine's independently checked contract
    // instead.
    const auto Own = Result.CallArgumentSources.find(Target);
    const bool Unbound =
        Own == Result.CallArgumentSources.end() || Own->second == Target;
    const auto ImportDeclared = [&](const std::map<va_t, int> &Arguments) {
      const auto At = Arguments.find(Target);
      return At != Arguments.end() && At->second >= 0 &&
             Image.findImportAt(Target) && Unbound;
    };
    // An image's summaries list their imports (CallEntryStackArgImports),
    // ascending as CallEntryStackArgs holds them.
    if (Result.CallEntryStackArgImports) {
      if (Unbound &&
          std::binary_search(Result.CallEntryStackArgImports->begin(),
                             Result.CallEntryStackArgImports->end(), Target))
        return true;
    } else if (ImportDeclared(Result.CallEntryStackArgs)) {
      return true;
    }
    return Result.OmittedCalleeStackArgs &&
           ImportDeclared(*Result.OmittedCalleeStackArgs);
  };
  std::vector<std::optional<std::set<unsigned>>> StackReads(Sources.size());
  while (!Work.empty()) {
    std::vector<uint64_t> WaveWeights;
    for (size_t I : Work)
      WaveWeights.push_back(Weights[I]);
    std::vector<SourceRegisterParameterReads> Reads(Work.size());
    std::vector<std::set<unsigned>> Destroyed(Work.size());
    parallelForEachWeighted(WaveWeights, [&](auto Claim, size_t N) {
      for (size_t W; (W = Claim()) < N;) {
        const size_t I = Work[W];
        Reads[W] = sourceRegisterParameterReads(
            *Sources[I], Facts, Remaining[I], Overwrites, ValueReads[I]);
        if (const auto At = OriginalBlocks.find(Sources[I]->Entry);
            At != OriginalBlocks.end() && !At->second.empty()) {
          // This original-CFG fact is independent of the changing source
          // register summaries. Reuse it across this phase's dependency waves.
          if (!StackReads[I])
            StackReads[I] = unobservedSourceStackParametersDeclaredBy(
                *Sources[I], At->second, Declared, Remaining[I], &Image);
          for (unsigned P : *StackReads[I])
            Reads[W].emplace(P, 0);
          Destroyed[W] = sourceRegisterInputOverwrites(
              *Sources[I], At->second, Reads[W], Overwrites,
              *OverwrittenSpills[I], Remaining[I]);
          // A proved original destruction also rules out a source input.
          // This includes the GS case, whose register proof cannot discard
          // even a transient spill observed by its exceptional cookie check.
          for (unsigned P : Destroyed[W])
            Reads[W].emplace(P, 0);
        }
      }
    });
    std::set<size_t> Next;
    for (size_t W = 0; W < Work.size(); ++W) {
      const va_t Entry = Sources[Work[W]]->Entry;
      auto &Known = Facts[Entry];
      bool Changed = false;
      for (const auto &[P, Bytes] : Reads[W]) {
        auto [At, Added] = Known.emplace(P, Bytes);
        if (Added || Bytes < At->second) {
          At->second = Bytes;
          Changed = true;
        }
      }
      for (unsigned P : Destroyed[W])
        Changed |= Overwrites[Entry].insert(P).second;
      if (Changed)
        if (const auto At = Callers.find(Entry); At != Callers.end())
          for (size_t I : At->second)
            if (Remaining[I])
              Next.insert(I);
    }
    Work.assign(Next.begin(), Next.end());
  }
  std::vector<uint64_t> CallerWeights;
  std::set<va_t> Emitted;
  for (const auto &Func : Result.MedFuncs) {
    Emitted.insert(Func.Entry);
    uint64_t Weight = 1;
    for (const auto &Block : Func.Blocks)
      Weight += Block.Ops.size();
    CallerWeights.push_back(Weight);
  }
  parallelForEachWeighted(CallerWeights, [&](auto Claim, size_t N) {
    for (size_t I; (I = Claim()) < N;) {
      replaceKnownSourceCallArguments(Result.MedFuncs[I], Facts);
      recoverX64FillReturns(Result.MedFuncs[I], Image);
      // Call-input recovery has settled as well. Reuse this worker instead
      // of creating another large-stack coordinator for each source query.
      markSettledSourceStackSpills(Result.MedFuncs[I], Image.Arch,
                                   Image.abiFormat(), &Image);
      captureX64CallRCX(Result.MedFuncs[I], Image, Result.CallUnreadGPRs,
                        Emitted);
    }
  });
  settleObjectRegions(Image, Result, OriginalBlocks, std::move(Callees));
}

bool applyMedIRRefusals(PipelineResult &Result,
                        const std::map<size_t, std::string> &Refused,
                        bool FailsRun) {
  if (Refused.empty())
    return true;
  std::map<va_t, size_t> Audits;
  for (size_t A = 0; A < Result.FunctionAudits.size(); ++A)
    Audits.try_emplace(Result.FunctionAudits[A].Entry, A);
  for (const auto &[I, Diagnostic] : Refused) {
    // A refused conversion leaves no MedFunc identity; LowIR keeps it.
    const LowFunc &Low = Result.LowFuncs[I];
    const auto [Found, Missing] =
        Audits.try_emplace(Low.Entry, Result.FunctionAudits.size());
    if (Missing) {
      PipelineFunctionAudit Added;
      Added.Entry = Low.Entry;
      Added.Name = Low.Name;
      Added.HasLowIR = true;
      Result.FunctionAudits.push_back(std::move(Added));
    }
    PipelineFunctionAudit &Audit = Result.FunctionAudits[Found->second];
    Audit.Disposition = PipelineFunctionDisposition::MedIRFailed;
    Audit.HasMedIR = false;
    Audit.MedIRVerified = false;
    Audit.Diagnostic = Diagnostic;
  }
  if (FailsRun) {
    Result.Error = Refused.begin()->second;
    Result.Success = false;
    return false;
  }
  // Later stages read both lists by the same index. Each keeps its order.
  auto Omit = [&](auto &List) {
    size_t Kept = 0;
    auto Next = Refused.begin();
    for (size_t I = 0; I < List.size(); ++I) {
      if (Next != Refused.end() && Next->first == I) {
        ++Next;
        continue;
      }
      if (Kept != I)
        List[Kept] = std::move(List[I]);
      ++Kept;
    }
    List.erase(List.begin() + Kept, List.end());
  };
  Omit(Result.LowFuncs);
  Omit(Result.MedFuncs);
  return true;
}

namespace {
// A narrow embedded declaration would make a test of a higher argument bit
// read an undefined value. Work backwards from a branch, through copies,
// masks and logical shifts. Require the same argument and bits on every
// incoming path. A full-width move alone is not a reason to widen an input.
struct KernelEntryBits {
  uint64_t Register;
  uint64_t Bits;
  bool operator==(const KernelEntryBits &) const = default;
};

std::optional<KernelEntryBits>
kernelBranchInput(const LowFunc &F, const LowBlock &Block, size_t &Work) {
  struct Slice {
    const LowBlock *B;
    size_t End;
    NdVar V;
    uint64_t Bits;
  };
  const auto &Branch = Block.Ops.back();
  llvm::SmallVector<Slice, 4> Pending;
  Pending.push_back({&Block, Block.Ops.size() - 1, Branch.Inputs[1], 1});
  std::optional<KernelEntryBits> Result;
  while (!Pending.empty()) {
    auto [B, End, V, Bits] = Pending.pop_back_val();
    if (!Work || !B->ExceptionalPreds.empty())
      return std::nullopt;
    if (const auto Root = F.ModuleAnalysisRoots.lower_bound(B->StartAddr);
        Root != F.ModuleAnalysisRoots.end() && *Root < B->EndAddr &&
        *Root != F.Entry)
      return std::nullopt;
    --Work;
    va_t Use = Branch.Addr;
    while (End) {
      if (!Work || !Bits || (!V.isReg() && !V.isTemp()))
        return std::nullopt;
      --Work;
      const auto &Op = B->Ops[--End];
      if (V.isTemp() && Op.Addr != Use)
        return std::nullopt;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::INDIR_BR)
        return std::nullopt;
      if (Op.Output.Space != V.Space || !Op.Output.Size)
        continue;
      if (Op.Output.Offset != V.Offset) {
        if (Op.Output.Offset < V.Offset + V.Size &&
            V.Offset < Op.Output.Offset + Op.Output.Size)
          return std::nullopt;
        continue;
      }
      if (Op.Output.Size > 8 || !Op.NumInputs ||
          (Bits & ~llvm::maskTrailingOnes<uint64_t>(8 * Op.Output.Size)))
        return std::nullopt;
      V = Op.Inputs[0];
      Use = Op.Addr;
      if (!V.Size || V.Size > 8)
        return std::nullopt;
      const uint64_t Width = llvm::maskTrailingOnes<uint64_t>(8 * V.Size);
      if (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) {
        Bits &= Width;
        continue;
      }
      if (Op.NumInputs != 2 || !Op.Inputs[1].isConst())
        return std::nullopt;
      const uint64_t C = Op.Inputs[1].Offset;
      if ((Op.Opcode == NdOp::INT_EQUAL || Op.Opcode == NdOp::INT_NOTEQUAL) &&
          !C && Bits == 1)
        Bits = Width;
      else if (Op.Opcode == NdOp::INT_AND)
        Bits &= C & Width;
      else if (Op.Opcode == NdOp::INT_RIGHT && C < 8u * V.Size)
        Bits = (Bits << C) & Width;
      else if (Op.Opcode == NdOp::INT_LEFT && C < 8u * V.Size)
        Bits = (Bits >> C) & Width;
      else
        return std::nullopt;
    }
    if (!V.isReg() || !Bits)
      return std::nullopt;
    if (B == &F.Blocks.front()) {
      const KernelEntryBits Input{V.Offset, Bits};
      if (Result && *Result != Input)
        return std::nullopt;
      Result = Input;
      continue;
    }
    if (B->Preds.empty() || B->Preds.size() > Work)
      return std::nullopt;
    Work -= B->Preds.size();
    for (int P : B->Preds) {
      if (P < 0 || static_cast<size_t>(P) >= F.Blocks.size() ||
          F.Blocks[P].Id != P || P >= B->Id)
        return std::nullopt;
      const auto &Pred = F.Blocks[P];
      Pending.push_back({&Pred, Pred.Ops.size(), V, Bits});
    }
  }
  return Result;
}

bool checkKernelNarrowInputs(const LowFunc &F, SourceFunctionTypeHint &Hint) {
  if (F.Blocks.empty() || F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() || !F.hasCompleteLiftCoverage() ||
      F.AnalysisOnly || !F.UnsafeIndirectBranchAddresses.empty() ||
      F.Blocks.size() > limits::ir::kSourceRegisterLeafOps)
    return false;
  size_t Work = limits::ir::kSourceRegisterCallOps;
  bool Changed = false;
  for (const auto &B : F.Blocks) {
    if (B.Ops.empty() || B.Ops.back().Opcode != NdOp::COND_BR ||
        B.Ops.back().NumInputs != 2)
      continue;
    auto Input = kernelBranchInput(F, B, Work);
    if (!Input || !llvm::isUInt<32>(Input->Bits))
      continue;
    for (auto &Param : Hint.Parameters) {
      auto &Loc = Param.Location;
      if (Loc.RegisterOffset != Input->Register || Loc.ValueBytes >= 4 ||
          (Input->Bits & llvm::maskTrailingOnes<uint64_t>(8 * Loc.ValueBytes)))
        continue;
      Loc.ValueBytes = 4;
      Param.Type = NdType::makeInt(4, Param.Type->IsSigned);
      Changed = true;
    }
  }
  return Changed;
}

/// The integer arguments each function of this run that \p Pending calls
/// directly can be passed: its emitted parameters, which both C routes pass
/// a defined callee exactly. They are the MedIR parameters this run settled
/// and those its debug declaration adds. A callee this proof may still
/// refuse, a variadic one, one a source type hint declares, or one whose
/// declaration places parameters off the platform convention is left out.
std::map<va_t, unsigned> settledCalleeIntegerArity(
    const BinaryImage &Image, const PipelineResult &Result,
    const std::vector<size_t> &Pending, const DebugContext *Dbg) {
  std::set<va_t> Targets;
  for (const size_t I : Pending)
    for (const MedBlock &Block : Result.MedFuncs[I].Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
            Op.Inputs[0].isConst())
          Targets.insert(Op.Inputs[0].ConstVal);
  const llvm::ArrayRef<uint64_t> Registers =
      getTargetRegInfo(Image.Arch).integerParamRegs(Image.abiFormat());
  std::map<va_t, unsigned> Arity;
  for (const MedFunc &Callee : Result.MedFuncs) {
    if (Callee.AnalysisOnly || !Targets.count(Callee.Entry) ||
        !Callee.CallReturnReads.empty() || Callee.IsVariadic ||
        Callee.SourceTypeHint)
      continue;
    unsigned Count = 0;
    for (const MedVar &Param : Callee.Params)
      for (size_t K = 0; K < Registers.size(); ++K)
        if (Param.RegOff == Registers[K])
          Count = std::max(Count, static_cast<unsigned>(K + 1));
    if (const auto Declared =
            Dbg ? Dbg->resolveFunction(Callee.Entry) : std::nullopt;
        Declared && Declared->enteredAt(Callee.Entry)) {
      if (Declared->IsVariadic || !Declared->PlatformConvention ||
          !Declared->ParamEntryLocations.empty())
        continue;
      Count = std::max(Count, static_cast<unsigned>(Declared->Params.size()));
    }
    Arity.emplace(Callee.Entry, Count);
  }
  return Arity;
}

/// The ARM64 unwinder restores the parent X29 when entering a funclet.
/// The C bridge passes the parent's incoming SP to catches. A direct
/// cleanup receives X29, adjusted by the calling parent's state table.
/// A continuation already has that function's entry register identities.
struct ARM64SourceFrames {
  struct ParentRegisters {
    uint64_t X29;
    std::optional<uint64_t> X19;

    bool operator==(const ParentRegisters &) const = default;
  };
  std::map<va_t, std::optional<ParentRegisters>> Funclets;
  std::map<va_t, coff_loader::ARM64UnwindFrame> Parents;

  std::map<va_t, coff_loader::ARM64NestedCatch> Nested;

  void collect(const BinaryImage &Image, llvm::ArrayRef<LowFunc> Functions) {
    // The unwind table describes the parent's X29. The local base in
    // X19 also includes its out-of-line push and the body allocation.
    std::map<va_t, uint32_t> Guarded;
    for (const auto &F : Functions)
      if (auto Bytes = seh_local_unwind::arm64CxxGuardFrame(Image, F))
        Guarded.emplace(F.Entry, *Bytes);
    for (const auto &EH : Image.ExceptionMetadata.Functions) {
      const auto Guard = Guarded.find(EH.CodeRange.Begin);
      const auto Local = Guard == Guarded.end() ? 0 : Guard->second;
      if (!EH.Cxx || EH.Encoding != ExceptionEncoding::ARM64Unpacked ||
          !coff_loader::msvcSourceCxxPersonality(EH.Personality) ||
          coff_loader::msvcCxxPart(*EH.Cxx, EH.CodeRange.Begin).Role !=
              coff_loader::MsvcCxxRole::Parent ||
          !coff_loader::msvcCxxBridgeRefusal(Image.Arch, EH, &Image, Local)
               .empty())
        continue;
      const auto Plan = coff_loader::arm64NestedCatch(Image, EH);
      const auto Frame = coff_loader::decodeARM64UnwindFrame(EH);
      if (!Frame || !Frame->FramePointerBytes)
        continue;
      ParentRegisters Registers{*Frame->FramePointerBytes, std::nullopt};
      if (EH.GSCookie)
        Registers.X19 = Local;
      Parents.emplace(EH.CodeRange.Begin, *Frame);
      if (Plan) {
        Nested.emplace(Plan->Catch, *Plan);
        Nested.emplace(Plan->Parent, *Plan);
      }
      auto Add = [&](va_t Entry) {
        const auto [It, New] = Funclets.emplace(Entry, Registers);
        if (!New && It->second != Registers)
          It->second.reset();
      };
      for (const auto &Try : EH.Cxx->TryBlocks)
        for (const auto &Catch : Try.Handlers)
          Add(Catch.HandlerVA);
      // The linker can fold one cleanup used by parents with different
      // stack sizes. Each table supplies the correct X29 at invocation.
      // An X19 base still needs the same displacement from X29 in every
      // parent, and a catch cannot silently change its calling convention.
      if (Registers.X19)
        *Registers.X19 -= Registers.X29;
      Registers.X29 = 0;
      for (const auto &Action : EH.Cxx->UnwindMap)
        if (Action.Kind == CxxUnwindAction::ActionKind::Direct)
          Add(Action.ActionVA);
    }
  }

  std::unique_ptr<LowFunc> project(const LowFunc &Low,
                                   const BinaryImage &Image) const {
    const auto Child = Funclets.find(Low.Entry);
    const auto Parent = Parents.find(Low.Entry);
    if (Low.Blocks.empty() ||
        (Child == Funclets.end() &&
         (Parent == Parents.end() || Low.CxxContinuationEntries.empty())))
      return {};
    // Cookie expansion verifies the original SP and X19 writes before
    // restoring the local base, FP and SP in a guarded parent's epilogue.
    if (Parent != Parents.end() && Child == Funclets.end() &&
        Low.ExceptionMetadata && Low.ExceptionMetadata->GSCookie)
      return {};
    const auto &TRI = getTargetRegInfo(Arch::AArch64);
    const auto Seed = seh_local_unwind::prependArm64FrameRegister;
    auto Result = std::make_unique<LowFunc>(Low);
    const auto Group = Nested.find(Low.Entry);
    if (Child != Funclets.end()) {
      if (!Child->second || Parent != Parents.end())
        throw LowToMedConversionError("ambiguous ARM64 C++ parent frame");
      Seed(Result->Blocks.front(), TRI.FramePointer,
           TRI.integerParamRegs(BinaryFormat::COFF)[1], Child->second->X29, -1);
      if (Child->second->X19)
        Seed(Result->Blocks.front(), a64reg::X19,
             TRI.integerParamRegs(BinaryFormat::COFF)[1], *Child->second->X19,
             -2);
      if (Group == Nested.end() && !Low.CxxContinuationEntries.empty()) {
        // The frame the local catch re-enters is already live. An ordinary
        // edge keeps the inherited X29. A disconnected branch needs the
        // same two coordinates as that edge, relative to different inputs.
        const auto &Resume = Low.CxxContinuationEntries.front();
        const auto Frame = Low.ExceptionMetadata
                               ? coff_loader::arm64LocalCatchResume(
                                     Image, *Low.ExceptionMetadata,
                                     Resume.SourceEntry, Resume.Target)
                               : std::nullopt;
        if (!Frame ||
            !llvm::all_of(Low.CxxContinuationEntries, [&](const auto &E) {
              return E.Target == Resume.Target &&
                     E.SourceEntry == Resume.SourceEntry;
            }))
          throw LowToMedConversionError(
              "unproved ARM64 C++ catch continuation");
        bool Found = false;
        for (auto &B : Result->Blocks) {
          for (const auto &Op : B.Ops) {
            if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::INDIR_BR)
              throw LowToMedConversionError(
                  "unknown ARM64 catch frame effects");
            if (!Op.Output.isReg() || Op.Seq < 0 ||
                (Op.Output.Offset != TRI.StackPointer &&
                 Op.Output.Offset != TRI.FramePointer))
              continue;
            if (Op.Addr == Low.Entry && Op.Output.Offset == TRI.StackPointer)
              continue;
            if (B.Ops.back().Opcode != NdOp::RETURN ||
                B.Ops.back().Addr != Op.Addr + 4 || !B.Succs.empty())
              throw LowToMedConversionError("changed ARM64 catch frame");
          }
          if (B.StartAddr != Resume.Target)
            continue;
          if (Found)
            throw LowToMedConversionError("ambiguous ARM64 catch continuation");
          Found = true;
          if (B.Preds.empty()) {
            Seed(B, TRI.StackPointer, TRI.StackPointer, Frame->StackBytes, -1);
            Seed(B, TRI.FramePointer,
                 TRI.integerParamRegs(BinaryFormat::COFF)[1],
                 Child->second->X29, -2);
          }
        }
        if (!Found)
          throw LowToMedConversionError("missing ARM64 catch continuation");
      }
      // Recreate the address in the successor, after the void constructor.
      // X29 is nonvolatile. The constructor and its base were both proved
      // to leave the object address in X0. Keep the call and its EH state.
      if (Group != Nested.end()) {
        const auto &Plan = Group->second;
        for (auto &B : Result->Blocks)
          if (B.StartAddr == Plan.AfterConstructor && B.Preds.size() == 1)
            Seed(B, TRI.integerParamRegs(BinaryFormat::COFF)[0],
                 TRI.FramePointer, Plan.ObjectBelowFP, -1);
      }
      // Project the proven ABI value, not the LR used to transfer control.
      if (Low.CxxContinuationExitAnalysisComplete) {
        std::map<std::pair<va_t, int>, NdVar> Returns;
        for (const auto &E : Low.CxxContinuationExits) {
          if (!E.Complete || E.Targets.empty())
            continue;
          // A shared RET observes the incoming X0 of the selected path.
          // Leave the join to SSA, including on a runtime resume.
          const auto Target = E.uniqueTarget();
          const auto Value =
              Target ? NdVar::codeAddress(*Target, TRI.PointerSize)
                     : NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
          Returns.emplace(std::make_pair(E.ReturnAddr, E.ReturnSeq), Value);
        }
        for (auto &B : Result->Blocks)
          for (auto &Op : B.Ops)
            if (Op.Opcode == NdOp::RETURN && Op.NumInputs == 1)
              if (const auto It = Returns.find({Op.Addr, Op.Seq});
                  It != Returns.end())
                Op.Inputs[0] = It->second;
      }
    } else {
      std::set<va_t> Entries;
      for (const auto &Entry : Low.CxxContinuationEntries)
        Entries.insert(Entry.Target);
      std::optional<bool> Shared;
      for (auto &B : Result->Blocks)
        if (Entries.count(B.StartAddr)) {
          if (!B.Preds.empty()) {
            // MedSSA restores the incoming-frame coordinate at the join.
            if (Group != Nested.end() &&
                B.StartAddr == Group->second.SharedReturn)
              continue;
            if (!Shared)
              Shared = sharedARM64CxxFrame(Low, Image).has_value();
            if (*Shared)
              continue;
            throw LowToMedConversionError(
                "shared ARM64 C++ continuation entry");
          }
          // Both registers are relative to the incoming SP. Prepend the
          // FP definition last so it reads SP before the stack allocation.
          Seed(B, TRI.StackPointer, TRI.StackPointer, Parent->second.StackBytes,
               -1);
          Seed(B, TRI.FramePointer, TRI.StackPointer,
               *Parent->second.FramePointerBytes, -2);
        }
    }
    return Result;
  }
};

enum class I386Visitor { None, Predicate, Visit, Next };

I386Visitor
forwardedI386Visitor(llvm::ArrayRef<LowOp> Before,
                     const DWARFDebugContext::I386RegisterForward &Call) {
  const auto Base = Call.RecordRegister ? Call.RecordRegister : x86reg::RBP;
  const auto Reload = [&](uint64_t Reg, int8_t Offset) {
    const int Disp = Offset + (Call.RecordRegister ? 0 : 8);
    const size_t Count = Disp ? 5 : 4;
    if (Before.size() < Count)
      return false;
    const auto Ops = Before.take_back(Count);
    const auto &Copy = Ops.back();
    if (Ops.front().Addr != Copy.Addr || Copy.Opcode != NdOp::COPY ||
        Copy.Output != NdVar::reg(Reg, 4) ||
        Copy.Inputs[0] != Ops[Count - 2].Output ||
        !i386WordLoad(Ops.drop_back(), Base, Disp))
      return false;
    Before = Before.drop_back(Count);
    return true;
  };
  // For a one-input dispatch the target occupies EDX. Match its load
  // after the EAX copy, not a prior arithmetic result or an entry value.
  const bool Visit =
      Call.NextMethodOffset && Reload(Call.TargetRegister, Call.TargetOffset);
  if (Call.NextMethodOffset && !Visit &&
      !Reload(Call.TargetRegister, *Call.NextMethodOffset))
    return I386Visitor::None;
  if (Before.empty())
    return I386Visitor::None;
  const auto &Move = Before.back();
  if (Move.Opcode != NdOp::COPY || Move.Output != NdVar::reg(x86reg::RAX, 4) ||
      Move.Inputs[0] != NdVar::reg(Call.CursorRegister, 4))
    return I386Visitor::None;
  if (Call.NextMethodOffset)
    return Visit ? I386Visitor::Visit : I386Visitor::Next;
  Before = Before.drop_back();

  // The loop may preserve its previous node between the member loads
  // and the cursor copy. Accept only a frame spill and a move into that
  // same unrelated saved register, never a clobber of either input.
  if (Call.RecordRegister && Before.size() >= 5 &&
      Before.back().Opcode == NdOp::COPY &&
      Before.back().Inputs[0] == NdVar::reg(x86reg::RAX, 4)) {
    const auto Save = Before.take_back(5);
    const auto Dest = Save.back().Output;
    const auto &Store = Save[3];
    const auto Offset = int64_t(Save[1].Inputs[1].Offset);
    if ((Dest != NdVar::reg(x86reg::RBX, 4) &&
         Dest != NdVar::reg(x86reg::RSI, 4) &&
         Dest != NdVar::reg(x86reg::RDI, 4)) ||
        Dest == NdVar::reg(Call.RecordRegister, 4) ||
        Dest == NdVar::reg(Call.CursorRegister, 4) ||
        Store.Opcode != NdOp::STORE ||
        Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Store.Inputs[0] != Save[2].Output || Store.Inputs[1] != Dest ||
        Store.Addr != Save.front().Addr || Offset >= 0 || Offset % 4 ||
        !i386WordAddress(Save.take_front(3), x86reg::RBP, Offset))
      return I386Visitor::None;
    Before = Before.drop_back(Save.size());
  }

  return Reload(Call.TargetRegister, Call.TargetOffset) &&
                 Reload(x86reg::RDX, Call.ContextOffset)
             ? I386Visitor::Predicate
             : I386Visitor::None;
}

// The compiler can omit stack call-site DIEs. Do not infer the suffix
// from the caller's prototype alone: require one matching PUSH [ebp+k]
// for each incoming word, in reverse stack order and without a gap.
bool forwardedI386Stack(llvm::ArrayRef<LowOp> Before, unsigned Words) {
  const auto SP = NdVar::reg(x86reg::RSP, 4);
  const auto BP = NdVar::reg(x86reg::RBP, 4);
  if (Before.size() > limits::kMaxCallSetupStackProofWork)
    return false;
  unsigned Pushed = 0;
  while (!Before.empty()) {
    const auto &Store = Before.back();
    Before = Before.drop_back();
    if (Store.Opcode != NdOp::STORE) {
      if (Store.Output == SP || Store.Output == BP ||
          Store.Opcode == NdOp::CALL || Store.Opcode == NdOp::INDIR_CALL ||
          Store.Opcode == NdOp::INTRINSIC)
        break;
      continue;
    }
    if (Store.NumInputs != 2 || Store.Inputs[0] != SP ||
        Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Before.size() < 5)
      break;
    const auto Push = Before.take_back(5);
    const auto &Load = Push[3], &Sub = Push[4];
    if (Push.front().Addr != Store.Addr)
      break;
    if (Pushed == Words ||
        !i386WordLoad(Push.take_front(4), x86reg::RBP, 8 + Pushed * 4) ||
        Store.Inputs[1] != Load.Output || Sub.Opcode != NdOp::INT_SUB ||
        Sub.Output != SP || Sub.Inputs[0] != SP || !Sub.Inputs[1].isConst() ||
        Sub.Inputs[1].Offset != 4)
      return false;
    ++Pushed;
    Before = Before.drop_back(Push.size());
  }
  return Pushed == Words;
}

struct I386ForwardResults {
  std::set<va_t> Pairs;
  LowToMedConverter::LinuxCallbackSites Methods;
};

void bindI386RegisterForwards(
    const BinaryImage &Image, const LowFunc &F,
    const FixedIntegerCallArguments &Args,
    const std::map<va_t, DWARFDebugContext::I386RegisterForward> &Forwards,
    DebugVirtualCallArguments &Sites, I386ForwardResults *Results) {
  if (Args.Parameters.size() < 2 || Image.functionHasBytePatch(F.Entry))
    return;
  if (Args.Parameters.size() <= 3 && !Results) {
    const auto It = Forwards.lower_bound(F.Entry);
    if (It == Forwards.end() || It->second.Caller != F.Entry)
      return;
  }
  for (const auto &B : F.Blocks)
    for (const auto &Inst : B.InstructionBoundaries) {
      if (Inst.OpCount != 1)
        continue;
      const auto &Op = B.Ops[Inst.FirstOp];
      if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
          Op.NumInputs != 1)
        continue;
      const auto It = Forwards.find(Inst.Address + Inst.Size);
      if (It == Forwards.end() || It->second.Caller != F.Entry)
        continue;
      const auto Reg = It->second.TargetRegister;
      if (Op.Opcode == NdOp::CALL
              ? (!Op.Inputs[0].isConst() ||
                 x86LinuxRetpolineRegister(Image, Op.Inputs[0].Offset) != Reg)
              : Op.Inputs[0] != NdVar::reg(Reg, 4))
        continue;
      const SourceCallOccurrenceKey Site{Op.Addr, Op.Seq, NdOp::INDIR_CALL,
                                         std::nullopt};
      if (Sites.Floating.contains(Site))
        continue;
      if (const unsigned Outputs = It->second.Outputs) {
        if (!Results || Args.Parameters.size() <= 3 ||
            Sites.Integers.contains(Site))
          continue;
        X86LinuxCall Method;
        if (It->second.ReturnsStatus)
          Method.Result = x86reg::RAX;
        else
          Method.ResultBytes = 0;
        auto &Inputs = Method.Arguments.Parameters;
        Inputs.assign(Args.Parameters.begin(), Args.Parameters.begin() + 3);
        for (unsigned I = 1; I < Outputs; ++I)
          Inputs.push_back({SourceABICarrierKind::Stack, 0, int64_t(I) * 4, 4});
        Results->Methods.try_emplace(Site, std::move(Method));
        continue;
      }
      if (It->second.CursorRegister) {
        if (Args.Parameters.size() > 3 || !F.hasCompleteLiftCoverage() ||
            Sites.Integers.contains(Site))
          continue;
        const auto Method = forwardedI386Visitor(
            llvm::ArrayRef(B.Ops).take_front(Inst.FirstOp), It->second);
        if (Method == I386Visitor::None)
          continue;
        // Consume the actual EAX/EDX values, not the entry arguments.
        FixedIntegerCallArguments Visitor;
        const unsigned Words = It->second.NextMethodOffset ? 1 : 2;
        Visitor.Parameters.assign(Args.Parameters.begin(),
                                  Args.Parameters.begin() + Words);
        // Only the actual void member proves there is no result. Also
        // require the cursor to overwrite all of EAX before any read;
        // if the code disagrees, retain the ordinary return carrier.
        const auto After = llvm::ArrayRef(B.Ops).drop_front(Inst.FirstOp + 1);
        const auto AX = NdVar::reg(x86reg::RAX, 4);
        if (Results && Op.Output == AX &&
            (Method == I386Visitor::Next ||
             (Method == I386Visitor::Visit && !After.empty() &&
              After.front().Opcode == NdOp::COPY &&
              After.front().Output == AX &&
              After.front().Inputs[0] ==
                  NdVar::reg(It->second.CursorRegister, 4)))) {
          X86LinuxCall ABI;
          ABI.Arguments = std::move(Visitor);
          if (Method == I386Visitor::Next)
            ABI.Result = x86reg::RAX;
          else
            ABI.ResultBytes = 0;
          Results->Methods.try_emplace(Site, std::move(ABI));
        } else
          Sites.Integers.try_emplace(Site, std::move(Visitor));
        continue;
      }
      if (It->second.ReturnsPair) {
        if (!Results || Args.Parameters.size() != 3)
          continue;
      } else if (Args.Parameters.size() <= 3 ||
                 !forwardedI386Stack(
                     llvm::ArrayRef(B.Ops).take_front(Inst.FirstOp),
                     Args.Parameters.size() - 3))
        continue;
      // LowToMed translates a checked retpoline into the same register
      // dispatch as a native indirect call. Keep the mutable target.
      if (Sites.Integers.try_emplace(Site, Args).second &&
          It->second.ReturnsPair)
        Results->Pairs.insert(Op.Addr);
    }
}

} // namespace

bool refuseObservedCallReturnReads(const BinaryImage &Image,
                                   PipelineResult &Result, bool FailsRun,
                                   const DebugContext *Dbg) {
  if (!projectGoMixedResultFrames(Image, Result, FailsRun, Dbg))
    return false;
  std::vector<size_t> Pending;
  for (size_t I = 0; I < Result.MedFuncs.size(); ++I)
    if (!Result.MedFuncs[I].CallReturnReads.empty())
      Pending.push_back(I);
  if (Pending.empty())
    return true;
  const std::map<va_t, unsigned> Arity =
      settledCalleeIntegerArity(Image, Result, Pending, Dbg);
  std::vector<std::optional<std::string>> Observations(Pending.size());
  parallelForEach(Pending.size(), [&](auto Claim, size_t Total) {
    for (size_t J; (J = Claim()) < Total;) {
      std::string Diagnostic;
      if (!validateObservedCallReturnReads(
              Result.MedFuncs[Pending[J]], Image, Diagnostic,
              sourceCallReturnReadWork(Result.MedFuncs[Pending[J]]), &Arity))
        Observations[J] = std::move(Diagnostic);
    }
  });
  std::map<size_t, std::string> Refused;
  for (size_t J = 0; J < Pending.size(); ++J) {
    MedFunc &Func = Result.MedFuncs[Pending[J]];
    Func.CallReturnReads.clear();
    if (!Observations[J])
      continue;
    Refused.emplace(Pending[J], "source MedIR failed for " + Func.Name + ": " +
                                    *Observations[J]);
  }
  return applyMedIRRefusals(Result, Refused, FailsRun);
}

namespace {

// The synthetic flag and register copies in LowIR have already been removed.
// Only an immediate extraction from the original word, with an optional low
// register view, is evidence for the inline bit index.
std::optional<unsigned> singleBitUse(llvm::ArrayRef<MedOp> Ops) {
  auto Value = Ops.front().Output;
  unsigned Shift = 0;
  bool Narrowed = false;
  for (const auto &Op : Ops.drop_front()) {
    if (Op.Dead)
      continue;
    if (Op.NumInputs != 2 || Op.Inputs[0] != Value ||
        Op.Inputs[0].Size != Value.Size || !Op.Inputs[1].isConst())
      return std::nullopt;
    const uint64_t Imm = Op.Inputs[1].ConstVal;
    if (Op.Opcode == NdOp::INT_RIGHT && !Shift && !Narrowed && Imm &&
        Imm < 32 && Op.Output.Size == Value.Size)
      Shift = static_cast<unsigned>(Imm);
    else if (Op.Opcode == NdOp::SUBBYTES && !Narrowed && !Imm &&
             Value.Size == 8 && Op.Output.Size == 4)
      Narrowed = true;
    else if (Op.Opcode == NdOp::INT_AND && std::has_single_bit(Imm) &&
             Op.Output.Size == Value.Size && Shift + std::countr_zero(Imm) < 32)
      return Shift + std::countr_zero(Imm);
    else
      return std::nullopt;
    Value = Op.Output;
  }
  return std::nullopt;
}

// The address in SSA can be propagated through an earlier pointer load.
// Use the original instruction for the physical register and displacement.
bool wordLoadBase(llvm::ArrayRef<LowOp> Ops, int Seq, unsigned Word,
                  uint64_t &Base, int64_t &Disp) {
  if (Ops.size() < 3 || Ops.size() > 5)
    return false;
  const auto &Copy = Ops.front(), &Load = Ops[Ops.size() - 2],
             &Out = Ops.back();
  if (Copy.Opcode != NdOp::COPY || !Copy.Inputs[0].isReg() ||
      Copy.Inputs[0].Size != Word || Copy.Inputs[0].Offset == x86reg::RSP ||
      !Copy.Output.isTemp() || Load.Opcode != NdOp::LOAD || Load.Seq != Seq ||
      Load.Output.Size != Word || !Load.Output.isTemp() ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Out.Opcode != NdOp::COPY || Out.Inputs[0] != Load.Output ||
      !Out.Output.isReg())
    return false;
  Base = Copy.Inputs[0].Offset;
  Disp = 0;
  Ops = Ops.drop_front().drop_back(2);
  if (!Ops.empty() && Ops.front().Opcode == NdOp::INT_ADD) {
    const auto &Add = Ops.front();
    if (Add.Inputs[0] != Copy.Output || Add.Output != Copy.Output ||
        !Add.Inputs[1].isConst() || Add.Inputs[1].Offset > INT32_MAX)
      return false;
    Disp = Add.Inputs[1].Offset;
    Ops = Ops.drop_front();
  }
  if (Word == 8)
    return Ops.empty() && Load.Inputs[0] == Copy.Output;
  return Ops.size() == 1 && Ops.front().Opcode == NdOp::INT_ZEXT &&
         Ops.front().Inputs[0] == Copy.Output &&
         Load.Inputs[0] == Ops.front().Output;
}

void retainInlineWordBitReads(const BinaryImage &Image,
                              PipelineResult &Result) {
  std::vector<DWARFDebugContext::WordBitRead> Reads;
  std::vector<MedOp *> Loads;
  const unsigned Word = Image.getPointerSize();
  for (auto [I, F] : llvm::enumerate(Result.MedFuncs)) {
    const auto &Low = Result.LowFuncs[I];
    if (F.SkippedSSA || !F.CompleteLiftCoverage || Low.AnalysisOnly ||
        F.Entry != Low.Entry)
      continue;
    llvm::SmallDenseMap<va_t, std::pair<MedOp *, unsigned>, 4> Tests;
    for (auto &B : F.Blocks)
      for (auto [J, Op] : llvm::enumerate(B.Ops)) {
        if (Op.Opcode != NdOp::LOAD || Op.Dead || Op.SourceObserved ||
            Op.NumInputs != 1 || Op.Output.Size != Word || Op.OriginSeq < 0 ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None)
          continue;
        if (const auto Bit =
                singleBitUse(llvm::ArrayRef(B.Ops).drop_front(J))) {
          auto [At, Fresh] = Tests.try_emplace(Op.Addr, &Op, *Bit);
          if (!Fresh)
            At->second.first = nullptr;
        }
      }
    if (Tests.empty())
      continue;
    for (const auto &B : Low.Blocks)
      for (const auto &Inst : B.InstructionBoundaries) {
        auto It = Tests.find(Inst.Address);
        if (It == Tests.end() || !It->second.first)
          continue;
        auto [Load, Bit] = It->second;
        uint64_t Base;
        int64_t Disp;
        auto Ops = checkedInstructionOperations(B, Inst);
        if (!Ops || !wordLoadBase(*Ops, Load->OriginSeq, Word, Base, Disp))
          continue;
        Reads.push_back({F.Entry, Inst.Address, Inst.Size, Base, Disp, Bit});
        Loads.push_back(Load);
      }
  }
  if (!Reads.empty())
    for (auto I : DWARFDebugContext::embeddedVolatileBitReads(Image, Reads))
      Loads[I]->SourceObserved = true;
}

} // namespace

//===----------------------------------------------------------------------===//
// buildMedIR — Phase 2
//===----------------------------------------------------------------------===//

void Pipeline::buildMedIR(const BinaryImage &Img, const PipelineOptions &Opts,
                          PipelineResult &Result, DebugContext *Dbg) {
  auto Phase2Start = std::chrono::steady_clock::now();

  const size_t Total = Result.LowFuncs.size();
  std::vector<DebugVirtualCallArguments> VirtualArguments(Total);
  if (Dbg && Opts.usesSourceDeclarations())
    parallelForEach(Total, [&](auto Claim, size_t N) {
      for (size_t I; (I = Claim()) < N;)
        VirtualArguments[I] =
            debugCallSiteArguments(Img, Result.LowFuncs[I], *Dbg);
    });
  if (Dbg && !Opts.usesMachineMedIR()) {
    std::shared_ptr<const PipelineAnalysisCache::SymbolInventory> Inventory;
    std::optional<ItaniumVTableIndex> OwnTables;
    const auto Tables = [&]() -> const ItaniumVTableIndex & {
      if (auto *Cache = sharedAnalysisCache(Img, Opts)) {
        if (!Inventory)
          Inventory = PipelineAnalysisCache::SymbolInventory::of(Img, *Cache);
        return Inventory->virtualTables(Img);
      }
      if (!OwnTables)
        OwnTables.emplace(Img);
      return *OwnTables;
    };
    for (size_t I = 0; I < Total; ++I) {
      DebugVirtualCallArguments Followed =
          debugVirtualCallArguments(Img, Result.LowFuncs[I], *Dbg, Tables);
      VirtualArguments[I].Integers.merge(Followed.Integers);
      VirtualArguments[I].Floating.merge(Followed.Floating);
    }
  }
  ARM64SourceFrames CxxFrames;
  std::map<va_t, ThumbCxxFrame> ThumbFrames;
  // Use the same source-mode gate as continuation discovery in LowIR. A
  // whole-image LLVMC run also needs the parent's registers at those roots.
  if (Opts.usesSourceDeclarations() && Img.Arch == Arch::AArch64 &&
      Img.isCOFF())
    CxxFrames.collect(Img, Result.LowFuncs);
  if (Opts.usesSourceDeclarations() && Img.Arch == Arch::ARM && Img.isCOFF())
    ThumbFrames = thumbCxxFrames(Img, Result.LowFuncs);
  Result.MedFuncs.resize(Total);
  // Each worker owns one element; publish errors in stable function order
  // only after all workers have joined.
  std::vector<std::optional<std::string>> ConversionErrors(Total);

  // Runtime metadata is a source-rendering hint, not a rewrite ABI contract.
  // Patch/lift and safety evidence keep their existing independent semantics.
  std::map<va_t, const SourceFunctionTypeHint *> SourceHints;
  if (Result.InterpreterMachineSourceABI && Result.LowFuncs.size() == 1)
    SourceHints.emplace(Result.LowFuncs.front().Entry,
                        &*Result.InterpreterMachineSourceABI);
  if (Opts.usesSourceDeclarations())
    for (const auto &[Entry, Hint] : Opts.SourceTypeHints)
      SourceHints.emplace(Entry, &Hint);
  if (!Opts.usesMachineMedIR()) {
    for (const auto &Method : Img.ObjCMethods)
      if (objcMethodHasSourceBody(Method))
        SourceHints.emplace(Method.Implementation, &*Method.TypeHint);
  }

  std::map<va_t, SourceFunctionTypeHint> SourceEntryHints;
  std::map<va_t, FixedIntegerCallArguments> KernelEntryArguments;
  llvm::SmallVector<va_t, 1> IdlePolls;
  for (const auto &[Entry, Hint] : SourceHints)
    SourceEntryHints.emplace(Entry, *Hint);
  std::map<va_t, AArch64LinuxRoutineABI> KernelArgumentProbes;
  llvm::SmallDenseMap<va_t, unsigned, 8> WordCandidates;
  std::set<va_t> WordResults;
  AArch64BTFEvidence BTF;
  std::map<va_t, GPRFamilyMask> AllocationCallInputs;
  std::map<va_t, GPRFamilyMask> TrackingCallInputs;
  std::map<va_t, GPRFamilyMask> PageTableCallInputs;
  llvm::SmallVector<va_t, 32> VoidKernelTargets;
  if (Opts.usesSourceDeclarations() && Img.AArch64LinuxKernel) {
    std::shared_ptr<std::map<va_t, FixedIntegerCallArguments>> OmittedArguments;
    for (const auto &[Entry, ABI] : Img.AArch64LinuxKernel->RoutineABIs) {
      if (SourceEntryHints.contains(Entry) ||
          !linuxKernelSignatureIsCurrent(Img, Entry, ABI))
        continue;
      if (Dbg)
        if (const auto Decl = Dbg->resolveFunction(Entry);
            Decl && Decl->ReturnType)
          continue;
      // mm/page_alloc.c: current_alloc_flags(gfp_mask, alloc_flags)
      // and static_key_count(key) can precede the first write to X2.
      // Bound only the inputs they observe, not the registers they kill.
      if (ABI == AArch64LinuxRoutineABI::CurrentAllocFlags ||
          ABI == AArch64LinuxRoutineABI::StaticKeyCount) {
        AllocationCallInputs.emplace(
            Entry, ABI == AArch64LinuxRoutineABI::CurrentAllocFlags ? 3 : 1);
        continue;
      }
      // mte_sync_tags has one or two parameters depending on the build.
      // Its upper bound constrains forwarding, not its declaration.
      if (ABI == AArch64LinuxRoutineABI::PageTagSync ||
          ABI == AArch64LinuxRoutineABI::KVMHostStage2Memattr)
        PageTableCallInputs.emplace(Entry, 3);
      else if (ABI == AArch64LinuxRoutineABI::PageTableEntry)
        PageTableCallInputs.emplace(Entry, 1);
      if (ABI == AArch64LinuxRoutineABI::PageTagSync)
        continue;
      if (aarch64LinuxNeedsBody(ABI)) {
        KernelArgumentProbes.emplace(Entry, ABI);
        continue;
      }
      if (ABI == AArch64LinuxRoutineABI::CPUIdlePoll) {
        // The source has a void parameter list. A build may keep the return
        // value or optimize it away, so leave result recovery to the body.
        IdlePolls.push_back(Entry);
        KernelEntryArguments.try_emplace(Entry);
        Result.CallEntryIntegerArguments.mutate().try_emplace(Entry);
        Result.CallPrototypeArguments.insert(Entry);
        continue;
      }
      if (auto Hint = aarch64LinuxSVEContext(ABI)
                          ? linuxSVEBankSignature(Img, Entry, ABI)
                          : linuxKernelRoutineSignature(ABI)) {
        if (ABI == AArch64LinuxRoutineABI::DRMGTFModeComplex)
          KernelArgumentProbes.emplace(Entry, ABI);
        const unsigned Bytes = Hint->ReturnLocation.ValueBytes;
        if (Hint->ReturnLocation.Kind ==
                SourceABICarrierKind::IntegerRegister &&
            (Bytes == 1 || Bytes == 2 || Bytes == 4)) {
          KernelArgumentProbes.emplace(Entry, ABI);
          WordCandidates.try_emplace(Entry, Bytes);
        }
        if (ABI == AArch64LinuxRoutineABI::VoidFunction ||
            ABI == AArch64LinuxRoutineABI::KVMGuestInitHook ||
            ABI == AArch64LinuxRoutineABI::NullaryVoidHook)
          VoidKernelTargets.push_back(Entry);
        if (ABI == AArch64LinuxRoutineABI::ContextTrackingState)
          TrackingCallInputs.emplace(Entry, 1); // offset in W0
        // These contracts are fixed, scalar C calls. A patched body or an
        // overriding declaration above must not acquire this proof.
        if (ABI == AArch64LinuxRoutineABI::GFPZone ||
            ABI == AArch64LinuxRoutineABI::VmallocToPFN ||
            ABI == AArch64LinuxRoutineABI::NoReturnVoidFunction)
          AllocationCallInputs.emplace(
              Entry,
              ABI == AArch64LinuxRoutineABI::NoReturnVoidFunction ? 0 : 1);
        // A validated EL1 frame saves interrupted X8 and the other GPRs
        // in pt_regs. Bind the empty plan before stack/sret inference.
        if (ABI == AArch64LinuxRoutineABI::ExceptionFrame ||
            ABI == AArch64LinuxRoutineABI::ExceptionVectors)
          KernelEntryArguments.try_emplace(Entry);

        // Instrumented callees often begin with a sanitizer callback.
        // Omitted bodies do not use source hints. Give them the same
        // physical inputs so they cannot forward x1-x7 into the callback
        // and thereby acquire seven fictitious parameters themselves.
        // A verified exception body replays the complete assembly, including
        // scratch reads. LDG preserves the non-tag bits of its destination;
        // the ensuing UBFX extracts only the new tag. Neither X4 nor
        // the preceding X3 slot is a source argument.
        const bool PhysicalCopy =
            ABI == AArch64LinuxRoutineABI::CopyUser &&
            Img.AArch64LinuxKernel->ExceptionBodies.contains(Entry);
        // Neither the page wrappers nor the fragment cache refill
        // forward a caller's preferred_nid.
        // __guest_enter saves the host registers and restores the guest
        // before ERET. Those physical live-ins are not arguments from C.
        const bool FixedEntry =
            PhysicalCopy || ABI == AArch64LinuxRoutineABI::AllocatePages ||
            ABI == AArch64LinuxRoutineABI::PageFragCacheRefill ||
            ABI == AArch64LinuxRoutineABI::AllocateExactPages ||
            ABI == AArch64LinuxRoutineABI::FreeExactPages ||
            ABI == AArch64LinuxRoutineABI::DRMPrivateObjectInit ||
            ABI == AArch64LinuxRoutineABI::KVMDestroyHypVM ||
            ABI == AArch64LinuxRoutineABI::KVMModuleAllocDirect ||
            ABI == AArch64LinuxRoutineABI::VmallocToPFN ||
            ABI == AArch64LinuxRoutineABI::KVMPSCIHandler ||
            ABI == AArch64LinuxRoutineABI::KVMPSCICPUOn ||
            ABI == AArch64LinuxRoutineABI::KVMPSCICall ||
            ABI == AArch64LinuxRoutineABI::GunyahMsgSend ||
            ABI == AArch64LinuxRoutineABI::GunyahMsgRecv ||
            ABI == AArch64LinuxRoutineABI::GunyahRMCall ||
            ABI == AArch64LinuxRoutineABI::KVMGuestInitHook ||
            ABI == AArch64LinuxRoutineABI::FreeUnrefPage ||
            ABI == AArch64LinuxRoutineABI::FreePageOrder ||
            ABI == AArch64LinuxRoutineABI::FreePagesOK ||
            ABI == AArch64LinuxRoutineABI::FreePagesCore ||
            ABI == AArch64LinuxRoutineABI::AllocateZeroedPage ||
            ABI == AArch64LinuxRoutineABI::KVMGuestEntry ||
            ABI == AArch64LinuxRoutineABI::KVMInit || aarch64LinuxTProxy(ABI) ||
            ABI == AArch64LinuxRoutineABI::DRMGTFModeComplex ||
            ABI == AArch64LinuxRoutineABI::KVMArchInit ||
            ABI == AArch64LinuxRoutineABI::KVMInitStatus ||
            ABI == AArch64LinuxRoutineABI::KVMHypExecMappings ||
            ABI == AArch64LinuxRoutineABI::KVMHypIOMappings ||
            ABI == AArch64LinuxRoutineABI::KVMHypPrivateMapping ||
            ABI == AArch64LinuxRoutineABI::LockClassInit ||
            ABI == AArch64LinuxRoutineABI::FrequencyConstraintsInit ||
            ABI == AArch64LinuxRoutineABI::DeviceQoSAllocate ||
            ABI == AArch64LinuxRoutineABI::IRQModifyStatus ||
            ABI == AArch64LinuxRoutineABI::MgmtDeviceFound ||
            ABI == AArch64LinuxRoutineABI::MgmtDeviceFoundWithInstant ||
            ABI == AArch64LinuxRoutineABI::KVMSwitchParams ||
            ABI == AArch64LinuxRoutineABI::KVMSwitchPGD ||
            ABI == AArch64LinuxRoutineABI::KVMVCPURun ||
            ABI == AArch64LinuxRoutineABI::KVMVCPUHandler ||
            ABI == AArch64LinuxRoutineABI::KVMVGICv3State ||
            ABI == AArch64LinuxRoutineABI::VGICSetPhysState ||
            ABI == AArch64LinuxRoutineABI::VGICGetPhysLineLevel ||
            ABI == AArch64LinuxRoutineABI::KVMDebugSwitch ||
            ABI == AArch64LinuxRoutineABI::DelayCycles ||
            ABI == AArch64LinuxRoutineABI::PerCPUAllocationDump ||
            ABI == AArch64LinuxRoutineABI::EFIPrimaryOffset;
        if (FixedEntry || ABI == AArch64LinuxRoutineABI::KASANAccess ||
            ABI == AArch64LinuxRoutineABI::KASANRange) {
          llvm::SmallVector<TypeRef, 3> Types;
          for (const auto &Param : Hint->Parameters)
            Types.push_back(Param.Type);
          if (auto Args = fixedIntegerCallArguments(Img.Arch, Img.abiFormat(),
                                                    Hint->ReturnType, Types)) {
            if (FixedEntry)
              KernelEntryArguments.try_emplace(Entry, *Args);
            if (!OmittedArguments)
              OmittedArguments =
                  std::make_shared<std::map<va_t, FixedIntegerCallArguments>>(
                      imageIntegerCallArguments(Result));
            OmittedArguments->try_emplace(Entry, std::move(*Args));
            Result.CallPrototypeArguments.insert(Entry);
          }
        }
        const auto It = SourceEntryHints.emplace(Entry, std::move(*Hint)).first;
        SourceHints.emplace(Entry, &It->second);
      }
    }
    if (OmittedArguments)
      Result.OmittedCalleeIntegerArguments = std::move(OmittedArguments);
    // Do not expand an entire kernel's type graph for a selected function.
    // Only the requested entries and calls visible here need declarations.
    if (Img.BytePatchRanges.empty() &&
        !Img.AArch64LinuxKernel->ScalarDefinitions.empty()) {
      llvm::SmallDenseMap<va_t, SourceFunctionTypeHint *, 8> Narrow;
      bool Changed = false;
      const auto AddEmbedded = [&](va_t Entry, const LowFunc *Body) {
        if (SourceEntryHints.contains(Entry))
          return;
        auto Hint = linuxKernelScalarSignature(Img, Entry);
        if (!Hint)
          return;
        if (Dbg)
          if (const auto Decl = Dbg->resolveFunction(Entry);
              Decl && Decl->ReturnType)
            return;
        const auto It = SourceEntryHints.emplace(Entry, std::move(*Hint)).first;
        SourceHints.emplace(Entry, &It->second);
        // The checked scalar declaration also describes direct callers.
        // Without the target, a preceding call's result in X0 can become
        // an argument even when the selected definition takes none.
        if (!Opts.SourceCalleeTypeHints.contains(Entry))
          BTF.CallTargets.insert(Entry);
        if (llvm::any_of(It->second.Parameters, [](const auto &P) {
              return P.Location.ValueBytes == 1 || P.Location.ValueBytes == 2;
            })) {
          Narrow.try_emplace(Entry, &It->second);
          if (Body)
            Changed |= checkKernelNarrowInputs(*Body, It->second);
        }
      };
      // Check visible definitions before a caller can bind a narrower type.
      for (const auto &LF : Result.LowFuncs)
        AddEmbedded(LF.Entry, &LF);
      for (const auto &LF : Result.LowFuncs)
        for (const auto &B : LF.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                Op.Inputs[0].isConst())
              AddEmbedded(Op.Inputs[0].Offset, nullptr);
      // The checked CFI slot and the implementation share the same input
      // registers. Never change a user or debug declaration at either end.
      if (Changed)
        for (const auto &[Local, Public] :
             Img.AArch64LinuxKernel->ScalarForwarders) {
          auto *A = Narrow.lookup(Local);
          auto *B = Narrow.lookup(Public);
          if (!A || !B || A->Parameters.size() != B->Parameters.size())
            continue;
          for (auto [Left, Right] : llvm::zip(A->Parameters, B->Parameters)) {
            if (Left.Location.ValueBytes < Right.Location.ValueBytes)
              Left = Right;
            else if (Right.Location.ValueBytes < Left.Location.ValueBytes)
              Right = Left;
          }
        }
    }
  }
  // Callee-only declarations do not appear in SourceEntryHints. Their
  // physical inputs can differ from the kernel helper's usual contract.
  std::erase_if(AllocationCallInputs, [&](const auto &Input) {
    return Opts.SourceCalleeTypeHints.contains(Input.first) ||
           Result.CallUserPrototypes.count(Input.first);
  });
  auto SourceCalleeHints = SourceEntryHints;
  std::map<va_t, std::vector<MedReturnReg>> RecordResults;
  if (Opts.usesSourceDeclarations() && Img.MIPS && Dbg &&
      (Dbg->hasAuthenticatedFunctionSignatures() ||
       Dbg->hasUserFunctionDeclarations())) {
    std::set<va_t> Targets;
    for (const auto &LF : Result.LowFuncs) {
      if (!SourceEntryHints.contains(LF.Entry)) {
        std::vector<SourceParameterPiece> Pieces;
        if (auto Hint = mips::recordSourceABI(Img, *Dbg, LF.Entry, &Pieces)) {
          const auto It =
              SourceCalleeHints.emplace(LF.Entry, std::move(*Hint)).first;
          // The machine entry still receives the hidden pointer as an ordinary
          // input. Its typed wrapper owns the caller-provided result storage.
          if (Pieces.empty() &&
              It->second.ReturnLocation.Kind !=
                  SourceABICarrierKind::IndirectResultPointer &&
              llvm::none_of(It->second.Parameters, mips::isSplitRecordScalar)) {
            SourceEntryHints.emplace(LF.Entry, It->second);
            SourceHints.emplace(LF.Entry, &It->second);
          }
        }
        if (!Pieces.empty()) {
          auto &Registers = RecordResults[LF.Entry];
          for (const auto &P : Pieces) {
            const bool FP =
                P.Location.Kind == SourceABICarrierKind::FloatingRegister;
            Registers.push_back({P.Location.RegisterOffset,
                                 FP ? P.Location.ValueBytes : P.CarrierBytes,
                                 FP});
          }
        }
      }
      for (const auto &B : LF.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
            Targets.insert(Op.Inputs[0].Offset);
    }
    for (va_t Target : Targets)
      if (!SourceCalleeHints.contains(Target))
        if (auto Hint = mips::recordSourceABI(Img, *Dbg, Target))
          SourceCalleeHints.emplace(Target, std::move(*Hint));
  }
  auto SourceSites = Opts.usesSourceDeclarations()
                         ? Opts.SourceCallSiteHints
                         : decltype(Opts.SourceCallSiteHints){};
  const auto SEHRuntimeMemory = collectLowSEHRuntimeMemory(
      Img, Result.LowFuncs, Result.SEHWritableImageRanges.get());
  // Some local leaves take scratch GPRs *and* high SIMD inputs.
  // Neither end of this edge has an ordinary C spelling. Recover both the
  // call and the leaf, even when the user selected just the caller.
  std::map<va_t, AArch64PrivateRegisters> PrivateRegisters;
  const bool CheckPrivate = Opts.usesSourceDeclarations() &&
                            Img.Arch == Arch::AArch64 &&
                            Img.AArch64LinuxKernel && !Img.IsRelocatable;
  llvm::SmallVector<pipeline_detail::KernelReceiver, 4> BTFReceivers;
  const auto kernelDeclaration = [&](va_t Entry) {
    if (SourceCalleeHints.contains(Entry) ||
        Opts.SourceCalleeTypeHints.contains(Entry) ||
        SourceSites.contains(Entry) || Opts.SourceStackFrames.contains(Entry) ||
        Result.CallUserPrototypes.count(Entry) ||
        Result.CallPrototypeArguments.count(Entry) ||
        Img.AArch64LinuxKernel->RoutineABIs.contains(Entry))
      return true;
    if (Dbg)
      if (auto Decl = Dbg->resolveFunction(Entry); Decl && Decl->ReturnType)
        return true;
    return false;
  };
  const auto inspectKernelEntry = [&](const LowFunc &F, bool AsCallee) {
    auto Proof = inspectAArch64PrivateRegisters(F, Img, AsCallee);
    std::optional<pipeline_detail::KernelReceiver> Receiver;
    if (!Proof.Body && !AsCallee)
      Receiver = pipeline_detail::kernelReceiver(Img, F);
    if ((!Proof.Body && !Receiver) || kernelDeclaration(F.Entry))
      return;
    if (Proof.Body)
      PrivateRegisters.emplace(F.Entry, std::move(Proof));
    else
      BTFReceivers.push_back(*Receiver);
  };
  std::map<va_t, const LowFunc *> SourceCalleeFunctions;
  const bool ScalarLeaves =
      Img.Format == BinaryFormat::ELF && !Img.IsRelocatable &&
      (Img.Arch == Arch::PPC32 || Img.Arch == Arch::PPC32LE ||
       (isMIPSN32(Img.Arch) && Img.MIPS &&
        Img.MIPS->hasScalarFP64ABI(Img.Arch)));
  for (const auto &F : Result.LowFuncs) {
    SourceCalleeFunctions.emplace(F.Entry, &F);
    if (CheckPrivate)
      inspectKernelEntry(F, false);
    if (ScalarLeaves)
      if (auto Signature = scalarFloatingLeaf(F, Img.Arch))
        if (!Result.CallEntryIntegerArguments.get().contains(F.Entry) &&
            !Result.CallEntryFloatingArguments.get().contains(F.Entry)) {
          Result.CallEntryFloatingArguments.mutate().emplace(
              F.Entry, std::move(*Signature));
          Result.CallFloatReturns.mutate().try_emplace(F.Entry, 8);
        }
  }
  const auto MIPS16Runtime =
      !Opts.usesSourceDeclarations()
          ? std::map<va_t, pipeline_detail::MIPS16RuntimeTransport>{}
          : pipeline_detail::mips16RuntimeTransports(Img, Result.LowFuncs);
  if (Opts.usesSourceDeclarations())
    for (const auto &[Entry, Hint] : Opts.SourceCalleeTypeHints)
      SourceCalleeHints.insert_or_assign(Entry, Hint);

  // Per-callee callee-cleanup pop (x86 `ret imm`, the i386 SysV sret hidden-
  // pointer pop) so each caller's CALL to such a callee gets a post-call stack-
  // pointer correction during low->med translation.  Built once (read-only) and
  // shared across the parallel converters.
  std::map<va_t, int> CalleePop;
  for (const auto &LF : Result.LowFuncs)
    if (LF.CalleePopBytes > 0)
      CalleePop[LF.Entry] = LF.CalleePopBytes;
  // A stdcall import pops its arguments too: through its stub or its slot,
  // as its prototype or its stub's decoration counts them.  A stub lifted as
  // a function keeps what its own code says.
  for (const auto &[Address, Bytes] : Result.CallEntryStackPops)
    CalleePop.try_emplace(Address, Bytes);

  // GOT/pointer-slot VAs holding a stack-probe import (____chkstk_darwin).
  // Apple clang guards a large frame with a GOT-indirect probe call in the
  // prologue; the low->med converter clears that call's spurious x0 output
  // before SSA so it does not kill the live-in argument registers (see
  // setStackProbeSlots).  Built once (read-only) and shared across the parallel
  // converters.  Empty on non-Mach-O (ImportPtrSlots is only populated there)
  // -> no-op.
  std::set<va_t> StackProbeSlots;
  for (const auto &[SlotVA, SymName] : Img.ImportPtrSlots) {
    if (isDarwinStackProbeName(SymName))
      StackProbeSlots.insert(SlotVA);
  }

  // Weight each function by its LowIR op count so the heaviest translations
  // start first and the tail stays balanced (see parallelForEachWeighted).
  std::vector<uint64_t> Weight(Total, 1);
  for (size_t I = 0; I < Total; ++I) {
    uint64_t W = 1;
    for (const auto &B : Result.LowFuncs[I].Blocks)
      W += B.Ops.size();
    Weight[I] = W;
  }

  // The runtime routines a call may name, read once for the run, or once
  // for every run that shares the analysis cache.
  std::shared_ptr<const PipelineAnalysisCache::SymbolInventory> Inventory;
  std::map<va_t, Intrinsic> OwnRuntimeRoutines;
  const std::map<va_t, Intrinsic> *RuntimeRoutines = &OwnRuntimeRoutines;
  const ExecutableCodeOwnerIndex *CodeOwners = nullptr;
  if (PipelineAnalysisCache *Shared = sharedAnalysisCache(Img, Opts)) {
    Inventory = PipelineAnalysisCache::SymbolInventory::of(Img, *Shared);
    RuntimeRoutines = &Inventory->runtimeRoutineCalls(Img);
    CodeOwners = Inventory->existingCodeOwners(*Shared);
  } else {
    OwnRuntimeRoutines = runtimeRoutineCallsOf(Img, Img.Arch);
  }

  const auto LinuxCalls = x86LinuxCalls(Img);
  ELFIndexedData IndexedData(Img);
  // The immutable table evaluator asks about individual words. Visiting
  // all vmlinux fixups for each such read dominates conversion. Share one
  // lazy range index across workers and reconversions; the byte reader
  // still validates every overlap, including partial and duplicate records.
  std::optional<ReadOnlyBytesIndex> LocalFixups;
  const ReadOnlyBytesIndex &Fixups =
      Inventory ? Inventory->Fixups : LocalFixups.emplace(Img);
  const bool SettlesRecords = settlesMixedRecords(Img);
  auto Configure = [&](LowToMedConverter &Local) {
    Local.setBinaryImage(&Img, &IndexedData, CodeOwners);
    Local.setX86LinuxCalls(LinuxCalls);
    Local.setRuntimeRoutineCalls(RuntimeRoutines);
    if (!Opts.StaticAllocatorSlots.empty())
      Local.setStaticAllocationBindings(Opts.StaticAllocatorSlots,
                                        Opts.StaticReleaseSlots);
    Local.setSourceCallHintsEnabled(Opts.usesSourceDeclarations());
    Local.setSourceCallRuntimeHintsEnabled(!Opts.usesMachineMedIR());
    Local.setSourceEntryTypeHints(&SourceEntryHints);
    Local.setSourceCalleeTypeHints(&SourceCalleeHints);
    Local.setSourceCalleeFunctions(&SourceCalleeFunctions);
    if (!WordResults.empty())
      Local.setZeroExtendedWordResults(&WordResults);
    if (!BTF.CallTargets.empty() || !BTF.ObservedLoads.empty() ||
        !BTF.WideRecordResults.empty())
      Local.setAArch64BTFEvidence(&BTF);
    Local.setSettlesCalleeRecords(SettlesRecords);
    Local.setSEHFrameCallees(&SourceCalleeFunctions);
    const bool AnalysisFrame =
        Opts.MedAnalysisOnly || (Opts.LiftMode && !Opts.EmitLiftedLLVM &&
                                 !Opts.PatchMode && !Opts.SourceProjection);
    Local.setSEHFrameUse(
        !Opts.usesMachineMedIR()        ? LowSEHFrameUse::SourceProjection
        : Opts.usesSourceDeclarations() ? LowSEHFrameUse::SourceIdentity
        : AnalysisFrame                 ? LowSEHFrameUse::AnalysisIdentity
                                        : LowSEHFrameUse::InvocationIdentity);
    Local.setSourceReturnProjectionEnabled(Opts.usesSourceDeclarations());
    Local.setGoSupportLowering(Opts.usesSourceDeclarations() &&
                               Opts.allowsAnalysisRecovery());
    Local.setConstantDivisionRecovery(Opts.usesSourceDeclarations());
    Local.setPlainX86Floating(Opts.usesSourceDeclarations() &&
                              !Opts.ExactFloatingEnvironment);
    Local.setSEHRuntimeMemory(&SEHRuntimeMemory);
    Local.setObjCBlockCaptureCallFields(&Opts.ObjCBlockCaptureFields);
    Local.setObjCBlockParameterReceivers(&Opts.ObjCBlockParameterReceivers);
    Local.setObjCBlockCaptureReceivers(&Opts.ObjCBlockCaptureReceivers);
    Local.setCalleePopMap(&CalleePop);
    Local.setCallMayWriteGPRs(&Result.CallMayWriteGPRs.get());
    Local.setCallExitConstants(&Result.CallExitConstants.get());
    Local.setCallEntryReadGPRs(&Result.CallEntryReadGPRs.get());
    Local.setCallUnreadGPRs(&Result.CallUnreadGPRs.get());
    Local.setCallArgumentSources(&Result.CallArgumentSources.get());
    Local.setCallEntryStackArgs(&Result.CallEntryStackArgs.get());
    Local.setCallEntryStackSlots(&Result.CallEntryStackSlots);
    Local.setCallEntryArgumentCounts(&Result.CallEntryArgumentCounts);
    Local.setCallEntryFloatingArguments(
        &Result.CallEntryFloatingArguments.get());
    Local.setCallEntryIntegerArguments(&Result.CallEntryIntegerArguments.get());
    Local.setCallEntryVariadicArguments(
        &Result.CallEntryVariadicArguments.get());
    Local.setUserPrototypeCallees(&Result.CallUserPrototypes.get());
    Local.setCallDispatchThunks(&Result.CallDispatchThunks.get());
    Local.setCallArgumentForwarders(&Result.CallArgumentForwarders.get());
    Local.setCallVariadicFrom(&Result.CallVariadicFrom.get());
    Local.setHandlerArguments(&Result.HandlerArguments.get());
    Local.setStackProbeIndex(Result.StackProbeIndex.get());
    Local.setFormattedCalls(&Result.FormattedCalls);
    Local.setStackProbeSlots(&StackProbeSlots);
  };
  // The same poll routine may return a value in one kernel build and have
  // none in another. A caller-only selection must read the omitted body
  // before its register SSA treats the call as a definition of x0.
  llvm::SmallDenseSet<va_t, 4> PollsToRead;
  for (const auto Entry : IdlePolls) {
    const auto Body = SourceCalleeFunctions.find(Entry);
    if (Body == SourceCalleeFunctions.end())
      PollsToRead.insert(Entry);
    else if (auto Hint = idlePollLiteralResult(*Body->second)) {
      const auto It = SourceEntryHints.emplace(Entry, *Hint).first;
      SourceHints.emplace(Entry, &It->second);
      SourceCalleeHints.emplace(Entry, std::move(*Hint));
    }
  }
  // A compiler can specialize away the user flag in RCU and the nested
  // argument of lock_release. A name alone does not prove either change.
  // Inspect only direct callees actually required by this selection.
  llvm::SmallDenseSet<va_t, 4> Needed;
  AArch64VoidArgumentProof VoidArguments;
  llvm::SmallVector<va_t, 2> PendingRCU;
  std::optional<pipeline_detail::KernelCallEvidence> KernelCalls;
  const auto PublishEntry = [&](va_t Entry, SourceFunctionTypeHint Hint) {
    if (SourceCalleeFunctions.contains(Entry)) {
      const auto It = SourceEntryHints.emplace(Entry, Hint).first;
      SourceHints.emplace(Entry, &It->second);
    }
    SourceCalleeHints.emplace(Entry, std::move(Hint));
  };
  const auto inspect = [&](const LowFunc &Body) {
    const auto ABI = KernelArgumentProbes.at(Body.Entry);
    if (auto It = WordCandidates.find(Body.Entry); It != WordCandidates.end()) {
      if (pipeline_detail::returnsViaW0(Img, Body, It->second))
        WordResults.insert(Body.Entry);
      return;
    }
    const auto Publish = [&](SourceFunctionTypeHint Hint) {
      PublishEntry(Body.Entry, std::move(Hint));
    };
    if (aarch64LinuxVariableVCPUCall(ABI)) {
      if (auto Hint = KernelCalls->signature(Img, Body, ABI))
        Publish(std::move(*Hint));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::KVMVGICv3SetLR) {
      if (pipeline_detail::writesVGICListRegister(Img, Body))
        if (auto Hint = linuxKernelRoutineSignature(ABI))
          Publish(std::move(*Hint));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::SVEProbeVQs) {
      if (pipeline_detail::specializedSVEProbe(Img, Result, Body,
                                               SourceCalleeFunctions))
        Publish(
            *linuxKernelRoutineSignature(AArch64LinuxRoutineABI::VoidFunction));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::KVMHypInitProtection) {
      if (auto Hint = hypInitProtectionSignature(Img, Body))
        Publish(std::move(*Hint));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::PageTableInstall) {
      if (auto Hint = pipeline_detail::pageTableInstallSignature(
              Img, Body, PageTableCallInputs))
        Publish(std::move(*Hint));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::ContextTrackingTransition) {
      if (pipeline_detail::specializedContextTransition(Img, Body,
                                                        TrackingCallInputs))
        Publish(
            *linuxKernelRoutineSignature(AArch64LinuxRoutineABI::VoidFunction));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::DRMGTFModeComplex) {
      // drm_mode_create may allocate without observing dev. The signature
      // alone proves nothing about this build: X0 must be overwritten on
      // every returning path, including the early invalid-dimension exit.
      if (unreadAArch64Arguments(Img, Body, {}) & 1)
        Result.CallUnreadGPRs.mutate().try_emplace(Body.Entry, 1);
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::KVMModuleUnmap) {
      // The compiler can unroll every section and drop nr_secs while
      // retaining it in BTF. An unrelated call (e.g. vmalloc_to_pfn)
      // before the first X2 write must not itself observe that input.
      const bool Fixed =
          !SourceSites.contains(Body.Entry) &&
          (unreadAArch64VoidArguments(Img, Body, &AllocationCallInputs) &
           (1u << 2));
      Publish(*linuxKernelRoutineSignature(
          Fixed ? AArch64LinuxRoutineABI::KVMModuleUnmapFixed : ABI));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::NodePageAllocation) {
      // Non-NUMA builds can omit preferred_nid. The entire allocation
      // body must still prove that no path observes the incoming X2.
      constexpr GPRFamilyMask Node = 1u << 2;
      // These bounds describe targets, not individually annotated sites.
      if (!SourceSites.contains(Body.Entry) &&
          (unreadAArch64Arguments(Img, Body, AllocationCallInputs) & Node))
        Result.CallUnreadGPRs.mutate().try_emplace(Body.Entry, Node);
      return;
    }
    if (aarch64LinuxVariableInputs(ABI)) {
      const auto *Effect = VoidArguments.add(Img, Body);
      if (!Effect)
        return;
      if (ABI != AArch64LinuxRoutineABI::RCUEnterCommon) {
        if (auto Variant = pipeline_detail::kernelInputVariant(
                *Effect, ABI, VoidKernelTargets))
          if (auto Hint = linuxKernelRoutineSignature(*Variant))
            Publish(std::move(*Hint));
        return;
      }
      // An outlined EQS transition can pass through a no-argument call
      // before reaching another specialized helper. Follow only admitted
      // RCU bodies, including when neither callee was selected for output.
      for (va_t Target : Effect->Callees)
        if (Needed.contains(Target) && KernelArgumentProbes.at(Target) == ABI) {
          Needed.erase(Target);
          PendingRCU.push_back(Target);
        }
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::WakeIRQInsert) {
      if (pipeline_detail::specializedWakeIRQ(Img, Body))
        Publish(*linuxKernelRoutineSignature(ABI));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::KeyLink ||
        ABI == AArch64LinuxRoutineABI::UFSHPBDestroyLU) {
      // The notification consumer or the access to the host adapter
      // can be compiled out. Prove x0 unused before filling that slot;
      // the key or SCSI device still arrives in x1.
      if (unreadAArch64VoidArguments(Img, Body) & 1)
        Result.CallUnreadGPRs.mutate().try_emplace(Body.Entry, 1);
      Publish(*linuxKernelRoutineSignature(ABI));
      return;
    }
    if (ABI == AArch64LinuxRoutineABI::LockRelease) {
      const auto Unread = unreadAArch64VoidArguments(Img, Body);
      if (Unread & 2)
        Result.CallUnreadGPRs.mutate().try_emplace(Body.Entry, Unread);
    }
  };
  llvm::SmallVector<const LowFunc *, 4> SelectedProbes;
  for (const auto &[Entry, ABI] : KernelArgumentProbes)
    if (const auto It = SourceCalleeFunctions.find(Entry);
        It != SourceCalleeFunctions.end()) {
      if (aarch64LinuxNeedsBTF(ABI))
        BTFReceivers.push_back({Entry});
      else
        SelectedProbes.push_back(It->second);
    } else if (ABI == AArch64LinuxRoutineABI::DRMGTFModeComplex ||
               !SourceCalleeHints.contains(Entry) ||
               WordCandidates.contains(Entry))
      Needed.insert(Entry);
  llvm::SmallVector<va_t, 2> Omitted;
  llvm::SmallVector<va_t, 1> OmittedPolls;
  llvm::SmallDenseSet<va_t, 4> Forwarders;
  for (const LowFunc &Caller : Result.LowFuncs) {
    if (!CheckPrivate && PollsToRead.empty() && Needed.empty())
      break;
    for (const LowBlock &Block : Caller.Blocks)
      for (const LowOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst()) {
          const va_t Target = Op.Inputs[0].Offset;
          if (PollsToRead.erase(Target))
            OmittedPolls.push_back(Target);
          else if (Needed.erase(Target)) {
            // Table-backed receivers do not require lifting an omitted body.
            if (aarch64LinuxNeedsBTF(KernelArgumentProbes.at(Target)))
              BTFReceivers.push_back({Target});
            else
              Omitted.push_back(Target);
          } else if (CheckPrivate) {
            if (auto Candidate =
                    pipeline_detail::kernelX0Forwarder(Img, Target);
                Candidate && Forwarders.insert(Target).second &&
                !SourceCalleeFunctions.contains(Target) &&
                !kernelDeclaration(Target))
              BTFReceivers.push_back(*Candidate);
          }
        }
  }
  const auto Variable = [&](va_t Entry) {
    return aarch64LinuxVariableVCPUCall(KernelArgumentProbes.at(Entry));
  };
  const bool NeedVCPU =
      llvm::any_of(SelectedProbes,
                   [&](const LowFunc *F) { return Variable(F->Entry); }) ||
      llvm::any_of(Omitted, Variable);
  if (NeedVCPU || !BTFReceivers.empty()) {
    KernelCalls.emplace(Img, Result, KernelArgumentProbes,
                        SourceCalleeFunctions, NeedVCPU);
    // Recover the same prototype when only the constructor is selected.
    // Only the extent survives this visit, never the borrowed callee.
    llvm::SmallVector<va_t, 4> Writers;
    for (const auto &Candidate : BTFReceivers) {
      const auto Target = KernelCalls->recordWriterTarget(Candidate);
      if (Target != InvalidVA && !SourceCalleeFunctions.contains(Target) &&
          !kernelDeclaration(Target))
        Writers.push_back(Target);
    }
    if (!Writers.empty()) {
      llvm::sort(Writers);
      Writers.erase(std::unique(Writers.begin(), Writers.end()), Writers.end());
      visitOmittedCallSignatureBodies(
          Img, Result, Writers, [&](const LowFunc &F) {
            if (auto R = pipeline_detail::kernelReceiver(Img, F);
                R &&
                R->Mode == pipeline_detail::KernelReceiver::Kind::RecordWriter)
              BTFReceivers.push_back(*R);
          });
    }
    // Bind uses before SSA as well as the definition. Otherwise a recursive
    // call can inherit X1 from a later printk in the previous iteration.
    KernelCalls->visitReceiverSignatures(
        Img, BTFReceivers, VoidKernelTargets, BTF,
        [&](va_t Target) {
          return PrivateRegisters.contains(Target) || kernelDeclaration(Target);
        },
        PublishEntry);
  }
  for (const auto *F : SelectedProbes)
    inspect(*F);
  if (!Omitted.empty())
    visitOmittedCallSignatureBodies(Img, Result, Omitted, inspect);
  while (!PendingRCU.empty()) {
    llvm::SmallVector<va_t, 2> Batch;
    Batch.swap(PendingRCU);
    visitOmittedCallSignatureBodies(Img, Result, Batch, inspect);
  }
  if (!VoidArguments.empty()) {
    // Empty contracts constrain observations, not clobbers. Solve the
    // admitted bodies together so selection and address order do not
    // decide whether an incoming X0 can reach a read.
    std::map<va_t, GPRFamilyMask> Inputs;
    for (va_t Target : VoidKernelTargets)
      Inputs.emplace_hint(Inputs.end(), Target, 0);
    const auto Void =
        linuxKernelRoutineSignature(AArch64LinuxRoutineABI::VoidFunction);
    for (const auto &[Entry, Unread] : VoidArguments.unread(Inputs)) {
      const auto ABI = KernelArgumentProbes.at(Entry);
      if ((Unread & 1) && ABI != AArch64LinuxRoutineABI::ArmPMUFreeIRQ &&
          ABI != AArch64LinuxRoutineABI::KVMTraceHostHCall &&
          ABI != AArch64LinuxRoutineABI::KVMPSCIRelay &&
          ABI != AArch64LinuxRoutineABI::KVMModuleLoad)
        PublishEntry(Entry, *Void);
    }
  }
  if (!OmittedPolls.empty()) {
    LowToMedConverter Callee;
    Configure(Callee);
    llvm::SmallVector<va_t, 1> VoidPolls;
    visitOmittedCallSignatureBodies(
        Img, Result, OmittedPolls, [&](const LowFunc &Body) {
          if (auto Hint = idlePollLiteralResult(Body)) {
            SourceCalleeHints.emplace(Body.Entry, std::move(*Hint));
            return;
          }
          try {
            PipelineResult Probe;
            Probe.CallArgumentSources = Result.CallArgumentSources;
            MedFunc &Func = Probe.MedFuncs.emplace_back(
                Callee.convert(Body, Img.Arch, Img.abiFormat(),
                               &KernelEntryArguments.at(Body.Entry)));
            if (Func.SkippedSSA || Func.DoesNotReturn)
              return;
            prepareMedStackAccesses(Func, Body, Img, MedStackProjection::Source,
                                    nullptr, false);
            inferMedTypes(Func, Img.Arch);
            if (provesOmittedIdlePollReturnsNoValue(Img, Probe, Dbg))
              VoidPolls.push_back(Body.Entry);
          } catch (const LowToMedConversionError &) {
            // A refused body does not supply a return contract.
          }
        });
    if (!VoidPolls.empty()) {
      const auto Hint =
          linuxKernelRoutineSignature(AArch64LinuxRoutineABI::VoidFunction);
      for (va_t Entry : VoidPolls)
        SourceCalleeHints.emplace(Entry, *Hint);
    }
  }
  if (!PrivateRegisters.empty()) {
    llvm::SmallVector<va_t, 4> Targets;
    for (const auto &[Entry, Proof] : PrivateRegisters)
      for (const auto &Step : Proof.Steps)
        if (Step.Target != InvalidVA && !PrivateRegisters.contains(Step.Target))
          Targets.push_back(Step.Target);
    if (!Targets.empty()) {
      llvm::sort(Targets);
      Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
      const auto Omitted =
          std::remove_if(Targets.begin(), Targets.end(), [&](va_t T) {
            const auto F = SourceCalleeFunctions.find(T);
            if (F == SourceCalleeFunctions.end())
              return false;
            inspectKernelEntry(*F->second, true);
            return true;
          });
      Targets.erase(Omitted, Targets.end());
      if (!Targets.empty())
        visitOmittedCallSignatureBodies(
            Img, Result, Targets,
            [&](const LowFunc &F) { inspectKernelEntry(F, true); },
            OmittedCalleeOrigin::PrivateBL);
    }
    for (auto &[Entry, Proof] : PrivateRegisters) {
      const auto F = SourceCalleeFunctions.find(Entry);
      if (F == SourceCalleeFunctions.end())
        continue;
      if (Proof.HasCall) {
        auto &Sites = VirtualArguments[F->second - Result.LowFuncs.data()];
        if (!bindAArch64PrivateCalls(*F->second, Proof, PrivateRegisters,
                                     Sites.Integers))
          Proof.Body.reset();
      } else if (Proof.isPrivateLeaf()) {
        // A naked leaf consumes the physical registers itself, not a
        // ninth integer parameter masquerading as result storage.
        KernelEntryArguments.try_emplace(Entry);
      } else {
        // The surrounding BL may rely on its preserved registers. This
        // fact alone must not change how the leaf itself is emitted.
        Proof.Body.reset();
      }
    }
  }

  std::map<va_t, I386ForwardResults> I386Results;
  // Recover the complete physical plan before SSA: a register that this
  // build of the callee ignores still occupies its slot before the first
  // pushed argument. Query only the selection and its direct callees.
  if (LinuxCalls && Img.Arch == Arch::X86 && Opts.usesSourceDeclarations() &&
      Img.hasSection(".debug_aranges")) {
    std::vector<va_t> Targets;
    Targets.reserve(Result.LowFuncs.size());
    for (const auto &Low : Result.LowFuncs) {
      Targets.push_back(Low.Entry);
      for (const auto &Block : Low.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
            Targets.push_back(Op.Inputs[0].Offset);
    }
    llvm::sort(Targets);
    Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
    std::erase_if(Targets, [&](va_t Entry) {
      return SourceCalleeHints.contains(Entry) ||
             Result.CallPrototypeArguments.count(Entry) ||
             LinuxCalls->Direct.contains(Entry) ||
             (Dbg && Dbg->resolveFunction(Entry));
    });
    const auto Order = callArgumentConvention(Img.Arch, Img.abiFormat())
                           ->AlternateRegisterOrder;
    std::map<va_t, DWARFDebugContext::I386RegisterForward> Forwards;
    I386OutputCalls Outputs;
    const auto OutputPath = [&](va_t Caller, va_t PC, uint64_t Target)
        -> std::optional<DWARFDebugContext::I386OutputCall> {
      const auto F = SourceCalleeFunctions.find(Caller);
      if (F == SourceCalleeFunctions.end())
        return std::nullopt;
      return Outputs.lookup(Img, *F->second, PC, Target);
    };
    const auto MethodPath = [&](va_t Caller, va_t Begin, va_t PC,
                                uint64_t Target,
                                const std::array<uint64_t, 3> &Inputs)
        -> std::optional<std::array<uint32_t, 2>> {
      const auto F = SourceCalleeFunctions.find(Caller);
      if (F == SourceCalleeFunctions.end())
        return std::nullopt;
      return LinuxCalls->i386ForwardedMethod(Img, *F->second, Begin, PC, Target,
                                             Inputs);
    };
    for (const auto &[Entry, Widths] :
         DWARFDebugContext::embeddedI386RegparmParameters(
             Img, Targets, &Forwards, MethodPath, OutputPath)) {
      // Preserve every word of the verified layout, including unused
      // high halves. A stacked record never fills unused register slots.
      size_t Words = 0;
      size_t Registers = 0;
      for (uint16_t Width : Widths) {
        Words += llvm::divideCeil(Width, 4u);
        if (Width <= 8 && Words <= Order.size())
          Registers = Words;
      }
      if (Words > limits::kMaxBoundSourceCallArgs)
        continue;
      Result.CallEntryArgumentCounts.emplace(Entry, Words);
      const bool BindCall = Words == Registers || Registers < Order.size();
      const bool Selected = SourceCalleeFunctions.contains(Entry);
      if (!Selected && !BindCall)
        continue;
      FixedIntegerCallArguments Args;
      Args.Parameters.reserve(Words);
      for (uint16_t Width : Widths) {
        for (unsigned J = 0; J < Width; J += 4) {
          const auto I = Args.Parameters.size();
          if (I < Registers) {
            const uint16_t Bytes = Width == 8 ? 4 : Width;
            Args.Parameters.push_back(
                {SourceABICarrierKind::IntegerRegister, Order[I], 0, Bytes});
          } else {
            Args.Parameters.push_back({SourceABICarrierKind::Stack, 0,
                                       int64_t(I - Registers + 1) * 4, 4});
          }
        }
      }
      // Register-only forwarding may have no setup. A shortened prefix
      // must also bind before SSA so even an omitted callee has the
      // correct calling convention. Keep the ordinary full-bank stack
      // suffix on the existing reaching-store scan.
      if (BindCall)
        Result.CallEntryIntegerArguments.mutate().try_emplace(Entry, Args);
      if (Selected)
        KernelEntryArguments.emplace(Entry, std::move(Args));
    }
    for (const auto &[_, Forward] : Forwards)
      if (Forward.ReturnsPair || Forward.NextMethodOffset || Forward.Outputs)
        I386Results.try_emplace(Forward.Caller);
    if (!Forwards.empty())
      for (auto [I, Low] : llvm::enumerate(Result.LowFuncs)) {
        const auto It = KernelEntryArguments.find(Low.Entry);
        const auto Results = I386Results.find(Low.Entry);
        if (It != KernelEntryArguments.end() &&
            !Result.CallUserPrototypes.count(Low.Entry) &&
            !SourceSites.count(Low.Entry))
          bindI386RegisterForwards(
              Img, Low, It->second, Forwards, VirtualArguments[I],
              Results == I386Results.end() ? nullptr : &Results->second);
      }
  }
  // A projected LowIR body must remain alive until the source stack checks.
  // Each conversion owns its slot; no worker reads another worker's MedIR.
  std::vector<pipeline_detail::MIPS16CallSites> ProjectedMIPSSites(
      MIPS16Runtime.empty() ? 0 : Total);
  std::vector<std::unique_ptr<LowFunc>> ProjectedFunctions(Total);
  std::vector<uint8_t> Converted(Total, 0);
  std::vector<uint8_t> PendingStackProof(Total, 0);
  std::vector<MIPSReturnFrameFacts> MIPSFrames(
      Img.isELF() && !Img.IsRelocatable && !Opts.PatchMode &&
              (isMIPSO32(Img.Arch) || isMIPSN32(Img.Arch) ||
               isMIPSN64(Img.Arch))
          ? Total
          : 0);
  const auto OriginalMIPSBody = [&](const LowFunc &Body) {
    return !Body.AnalysisOnly && !Img.functionHasBytePatch(Body.Entry) &&
           (Img.BytePatchRanges.empty() ||
            llvm::none_of(Body.Blocks,
                          [&](const auto &Block) {
                            return Block.EndAddr <= Block.StartAddr ||
                                   Img.hasBytePatchIn(Block.StartAddr,
                                                      Block.EndAddr -
                                                          Block.StartAddr);
                          })) &&
           !Result.CallUserPrototypes.count(Body.Entry) &&
           !SourceSites.contains(Body.Entry) &&
           !SourceEntryHints.contains(Body.Entry);
  };
  // The evidence must outlive every conversion that borrows the frame facts.
  MIPSReturnFrameFacts::ResultOrigins CalleeResults;
  const auto VisitUntypedTargets = [&](const LowFunc &Caller, auto Visit) {
    for (const auto &Block : Caller.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
            Op.Inputs[0].isConst() &&
            !SourceCalleeHints.contains(Op.Inputs[0].Offset))
          Visit(Op.Inputs[0].Offset);
  };
  std::map<va_t, CalleeEntryRegisters> CalleeRegisters;
  if (!MIPSFrames.empty() && (isMIPSN32(Img.Arch) || isMIPSN64(Img.Arch))) {
    // Complete the read-only table before starting the conversion workers.
    std::set<va_t> Targets;
    for (const auto &Caller : Result.LowFuncs)
      VisitUntypedTargets(Caller, [&](va_t Entry) { Targets.insert(Entry); });
    CalleeRegisters = mipsEntryRegisterReads(Img, Result, std::move(Targets),
                                             Dbg, OriginalMIPSBody);
    if (!CalleeRegisters.empty())
      for (auto &Facts : MIPSFrames)
        Facts.CalleeRegisters = &CalleeRegisters;
  }
  std::set<va_t> ConfinedCallees, PrivateStackLeaves;
  // The shape of a LowIR CFG is not a converted body. Publishing empty
  // blocks here would let a source emitter invent a default return value.
  auto RefuseConversion = [&](size_t I, std::string Reason) {
    Converted[I] = 0;
    ProjectedFunctions[I].reset();
    ConversionErrors[I] = std::move(Reason);
  };
  const auto BoundEntries = Opts.usesSourceDeclarations() && Dbg &&
                                    Img.Arch == Arch::AArch64 &&
                                    Img.abiFormat() == BinaryFormat::COFF
                                ? Dbg->boundFunctionEntries()
                                : llvm::ArrayRef<va_t>{};
  const auto &BoundArguments = imageIntegerCallArguments(Result);
  std::optional<va_t> PostWrite;
  if (Img.AArch64LinuxKernel && Opts.usesSourceDeclarations()) {
    const auto &ABIs = Img.AArch64LinuxKernel->RoutineABIs;
    for (va_t Entry : BTF.CallTargets)
      if (auto It = ABIs.find(Entry);
          It != ABIs.end() &&
          It->second == AArch64LinuxRoutineABI::LogPostWriteMMIO)
        PostWrite = Entry;
  }
  auto ConvertOne = [&](LowToMedConverter &Local, size_t I) {
    Converted[I] = 0;
    PendingStackProof[I] = 0;
    if (MIPS16Runtime.contains(Result.LowFuncs[I].Entry)) {
      ConversionErrors[I] = "MIPS16 runtime helper uses a private register "
                            "convention; retain the native runtime helper";
      return;
    }
    try {
      // Recover both result words at the same time as the register-only
      // arguments, before the dispatch spill can become a stack argument.
      const LowToMedConverter::LinuxCallbackSites *Methods = nullptr;
      if (!I386Results.empty()) {
        const auto P = I386Results.find(Result.LowFuncs[I].Entry);
        Local.setI64IndirectSites(P == I386Results.end() ? nullptr
                                                         : &P->second.Pairs);
        if (P != I386Results.end() && !P->second.Methods.empty())
          Methods = &P->second.Methods;
      }
      Local.setCallSiteIntegerArguments(&VirtualArguments[I].Integers);
      Local.setCallSiteFloatingArguments(&VirtualArguments[I].Floating);
      Local.setCallSiteVariadicArguments(&VirtualArguments[I].Variadic);
      const auto ResultWords = RecordResults.find(Result.LowFuncs[I].Entry);
      Local.setMIPSRecordResult(ResultWords != RecordResults.end()
                                    ? llvm::ArrayRef(ResultWords->second)
                                    : llvm::ArrayRef<MedReturnReg>());
      const auto Sites = SourceSites.find(Result.LowFuncs[I].Entry);
      Local.setSourceCallSiteHints(Opts.usesSourceDeclarations() &&
                                           Sites != SourceSites.end()
                                       ? &Sites->second
                                       : nullptr);
      const auto Frame = Opts.SourceStackFrames.find(Result.LowFuncs[I].Entry);
      auto &Projected = ProjectedFunctions[I];
      Projected.reset();
      if (!CxxFrames.Parents.empty())
        Projected = CxxFrames.project(Result.LowFuncs[I], Img);
      const auto Thumb = ThumbFrames.find(Result.LowFuncs[I].Entry);
      // A guarded parent needs its raw SP and helper calls until the
      // physical prologue and epilogue have been certified together.
      if (Thumb != ThumbFrames.end() && !Thumb->second.Guarded) {
        Projected = std::make_unique<LowFunc>(Result.LowFuncs[I]);
        projectThumbCxxFrame(*Projected, Thumb->second);
      }
      if (!MIPS16Runtime.empty()) {
        auto &Mapped = ProjectedMIPSSites[I];
        Mapped.clear();
        const auto *Physical =
            Sites == SourceSites.end() ? nullptr : &Sites->second;
        if (auto Expanded = pipeline_detail::projectMIPS16RuntimeCalls(
                Img, Result.LowFuncs[I], MIPS16Runtime, Physical, &Mapped))
          Projected = std::make_unique<LowFunc>(std::move(*Expanded));
        if (!Mapped.empty())
          Local.setSourceCallSiteHints(&Mapped);
      }
      if (!Opts.usesMachineMedIR() && Frame != Opts.SourceStackFrames.end()) {
        std::string Error;
        auto FrameSource =
            projectSourceStackFrame(Projected ? *Projected : Result.LowFuncs[I],
                                    Img.Arch, Frame->second, Error);
        if (!FrameSource)
          throw LowToMedConversionError(Error);
        Projected = std::make_unique<LowFunc>(std::move(*FrameSource));
      }
      // A source view gives each path that shares a formatted call its own:
      // a call the user declared something about stays the one it names.
      std::map<va_t, FormattedCall> OwnCalls;
      const auto ForgetOwnCalls =
          llvm::make_scope_exit([&] { Local.setOwnFormattedCalls(nullptr); });
      if (const auto Shared =
              Result.SharedFormattedCalls.find(Result.LowFuncs[I].Entry);
          Shared != Result.SharedFormattedCalls.end() && !Projected &&
          medStackProjection(Opts) == MedStackProjection::Source &&
          Sites == SourceSites.end())
        if (auto Apart = pipeline_detail::projectSharedFormattedCalls(
                Result.LowFuncs[I], Shared->second, OwnCalls)) {
          Projected = std::make_unique<LowFunc>(std::move(*Apart));
          Local.setOwnFormattedCalls(&OwnCalls);
        }
      const auto &Low = Projected ? *Projected : Result.LowFuncs[I];
      if (!MIPSFrames.empty())
        Local.setMIPSReturnFrameFacts(
            !Projected && OriginalMIPSBody(Low) ? &MIPSFrames[I] : nullptr);
      const FixedIntegerCallArguments *BoundEntry = nullptr;
      if (const auto KernelEntry = KernelEntryArguments.find(Low.Entry);
          KernelEntry != KernelEntryArguments.end())
        BoundEntry = &KernelEntry->second;
      else if (llvm::binary_search(BoundEntries, Low.Entry))
        if (auto It = BoundArguments.find(Low.Entry);
            It != BoundArguments.end())
          BoundEntry = &It->second;
      auto Attempt =
          Local.tryConvert(Low, Img.Arch, Img.abiFormat(), BoundEntry, Methods);
      if (!Attempt) {
        RefuseConversion(I, llvm::toString(Attempt.takeError()));
        return;
      }
      Result.MedFuncs[I] = std::move(*Attempt);
      if (Thumb != ThumbFrames.end() && !BoundEntry)
        Result.MedFuncs[I].ArmCxxLocalBytes = Thumb->second.StackBytes;
      Result.MedFuncs[I].AnalystStackFrame =
          !Opts.usesMachineMedIR() && Frame != Opts.SourceStackFrames.end();
      auto &MF = Result.MedFuncs[I];
      auto &LF = Result.LowFuncs[I];
      if (PostWrite && !LF.AnalysisOnly && !Img.functionHasBytePatch(MF.Entry))
        pipeline_detail::observeMMIOWrites(MF, *PostWrite);
      if (!PrivateRegisters.empty() && !Projected &&
          !MF.AArch64SVEContextRestore)
        if (const auto It = PrivateRegisters.find(Low.Entry);
            It != PrivateRegisters.end() && It->second.Body) {
          MF.AArch64SVEContextRestore = It->second.Body;
          // A physical vector pair is not a C integer or a single Q0
          // result. The naked body itself publishes every register.
          if (It->second.VectorPair)
            MF.SourceTypeHint = linuxKernelRoutineSignature(
                AArch64LinuxRoutineABI::VoidFunction);
        }
      trimFuncStorage(MF);
      MF.OriginalSize = LF.OriginalSize;
      MF.DebugName = LF.DebugName;
      MF.SourceFile = LF.SourceFile;
      MF.SourceLine = LF.SourceLine;
      auto Hint = SourceHints.find(MF.Entry);
      if (Hint != SourceHints.end())
        MF.SourceTypeHint = *Hint->second;
      else if (MF.AArch64SVEContextRestore && Opts.usesSourceDeclarations() &&
               Img.AArch64LinuxKernel) {
        const auto &Kernel = *Img.AArch64LinuxKernel;
        // Only bind the entry after its physical replay has been verified.
        if (Kernel.ColdContinuations.contains(MF.Entry))
          MF.SourceTypeHint =
              linuxKernelRoutineSignature(AArch64LinuxRoutineABI::VoidFunction);
        else if (const auto ABI = Kernel.RoutineABIs.find(MF.Entry);
                 ABI != Kernel.RoutineABIs.end() &&
                 (ABI->second == AArch64LinuxRoutineABI::Panic ||
                  ABI->second == AArch64LinuxRoutineABI::EFIRuntimeWrapper ||
                  ABI->second == AArch64LinuxRoutineABI::Printk)) {
          if (auto Hint = linuxKernelRoutineSignature(
                  ABI->second, /*VariadicForwarder=*/true)) {
            MF.IsVariadic = true;
            MF.VariadicFirstRegister = Hint->Parameters.size();
            MF.SourceTypeHint = std::move(*Hint);
          }
        }
      }
      Converted[I] = 1;
    } catch (const std::exception &Error) {
      RefuseConversion(I, Error.what());
    } catch (...) {
      RefuseConversion(I, "unknown error during LowIR conversion");
    }
  };
  MedCallReturnRanges CallReturns;
  bool CalleeFactsReady = false;
  auto FinishOne = [&](size_t I) {
    if (!Converted[I] || ConversionErrors[I])
      return;
    bool StackPrepared = false;
    try {
      auto &MF = Result.MedFuncs[I];
      const auto &Projected = ProjectedFunctions[I];
      prepareMedStackAccesses(MF, Projected ? *Projected : Result.LowFuncs[I],
                              Img, medStackProjection(Opts),
                              CalleeFactsReady ? &CallReturns : nullptr,
                              !CalleeFactsReady,
                              Result.InterpreterMachineSourceABI.has_value() &&
                                  Result.LowFuncs.size() == 1);
      StackPrepared = true;
      if (medStackProjection(Opts) == MedStackProjection::Source)
        expandSourceRegisterCalls(MF, Img, Result.CallRegisterLeaves);
      size_t MedOps = 0;
      for (const auto &Block : MF.Blocks)
        MedOps += Block.Ops.size();
      if (MF.Blocks.size() <= limits::kMaxStructurableMedBlocks &&
          MedOps <= static_cast<size_t>(limits::kMaxSSANodes))
        inferMedTypes(MF, Img.Arch);
    } catch (const LowToMedConversionError &Error) {
      ConversionErrors[I] = Error.what();
      PendingStackProof[I] = !StackPrepared;
    } catch (const std::exception &Error) {
      RefuseConversion(I, Error.what());
    } catch (...) {
      RefuseConversion(I, "unknown error while preparing MedIR");
    }
    if (!PendingStackProof[I])
      ProjectedFunctions[I].reset();
  };
  auto CompleteStackProofs = [&] {
    std::vector<size_t> Pending;
    std::vector<uint64_t> PendingWeight;
    for (size_t I = 0; I < Total; ++I)
      if (PendingStackProof[I]) {
        Pending.push_back(I);
        PendingWeight.push_back(Weight[I]);
      }
    if (Pending.empty())
      return;
    // Ordinary local proofs already completed the other functions. Only a
    // missing stack proof asks for the complete, immutable callee table, after
    // every conversion has joined. A second refusal remains a real error.
    CallReturns = sourceCallReturnRanges(Img, Result);
    CalleeFactsReady = true;
    parallelForEachWeighted(PendingWeight, [&](auto Claim, size_t N) {
      ReadOnlyBytesScope Reads(Fixups);
      for (size_t J; (J = Claim()) < N;) {
        const size_t I = Pending[J];
        ConversionErrors[I].reset();
        PendingStackProof[I] = 0;
        FinishOne(I);
        ProjectedFunctions[I].reset();
      }
    });
  };
  parallelForEachWeighted(Weight, [&](auto Claim, size_t N) {
    ReadOnlyBytesScope Reads(Fixups);
    LowToMedConverter Local;
    Configure(Local);
    for (size_t I; (I = Claim()) < N;) {
      ConvertOne(Local, I);
      FinishOne(I);
    }
  });
  const auto Reconvert = [&](llvm::ArrayRef<size_t> Indices) {
    if (Indices.empty())
      return;
    std::vector<uint64_t> ReconvertWeights;
    for (size_t I : Indices)
      ReconvertWeights.push_back(Weight[I]);
    parallelForEachWeighted(ReconvertWeights, [&](auto Claim, size_t N) {
      ReadOnlyBytesScope Reads(Fixups);
      LowToMedConverter Local;
      Configure(Local);
      for (size_t J; (J = Claim()) < N;) {
        const size_t I = Indices[J];
        ConversionErrors[I].reset();
        ConvertOne(Local, I);
        FinishOne(I);
      }
    });
  };
  if (!MIPSFrames.empty()) {
    // Join before reading another slot. Only a completed, original body
    // can help its immediate callers. Never chain facts through retries.
    llvm::SmallVector<va_t, 1> OmittedTargets;
    const auto NeedTarget = [&](va_t Target) {
      if (Target != InvalidVA && !SourceCalleeFunctions.contains(Target) &&
          !SourceCalleeHints.contains(Target))
        OmittedTargets.push_back(Target);
    };
    for (size_t I = 0; I < Total; ++I) {
      if (!Converted[I] || ConversionErrors[I]) {
        if (!Converted[I] && ConversionErrors[I]) {
          const auto &Facts = MIPSFrames[I];
          NeedTarget(Facts.NeededResultTarget);
          // The stack check stops at the first unknown boundary. A retry
          // must close every call, even if only the caller was selected.
          if (Facts.NeededStackTarget != InvalidVA)
            VisitUntypedTargets(Result.LowFuncs[I], NeedTarget);
        }
        continue;
      }
      if (MIPSFrames[I].UsesOnlyPrivateStack)
        PrivateStackLeaves.insert(Result.LowFuncs[I].Entry);
      if (MIPSFrames[I].WritesBelowEntry)
        ConfinedCallees.insert(Result.LowFuncs[I].Entry);
      if (MIPSFrames[I].ReturnedWord !=
          MIPSReturnFrameFacts::WordOrigin::Unknown)
        CalleeResults.emplace(Result.LowFuncs[I].Entry,
                              MIPSFrames[I].ReturnedWord);
    }
    // Inspect each omitted direct target once. Do not follow callees of
    // these bodies or change the selection or its published signatures.
    if (!OmittedTargets.empty()) {
      llvm::sort(OmittedTargets);
      OmittedTargets.erase(llvm::unique(OmittedTargets), OmittedTargets.end());
      std::optional<MIPSImportBindings> Imports;
      visitOmittedCallSignatureBodies(
          Img, Result, OmittedTargets, [&](const LowFunc &Body) {
            if (Body.Blocks.empty() || !OriginalMIPSBody(Body) ||
                Body.Blocks.front().StartAddr != Body.Entry ||
                Body.Blocks.front().EndAddr <= Body.Entry)
              return;
            MIPSReturnFrameFacts Facts;
            LowToMedConverter Callee;
            Configure(Callee);
            Callee.setSourceCallHintsEnabled(false);
            if (!Img.Imports.empty() &&
                llvm::any_of(Body.Blocks, [](const LowBlock &Block) {
                  return llvm::any_of(Block.Ops, [](const LowOp &Op) {
                    return Op.Opcode == NdOp::CALL ||
                           Op.Opcode == NdOp::INDIR_CALL;
                  });
                })) {
              if (!Imports)
                Imports = omittedMIPSImports(Img, Result, Dbg);
              Callee.setCallEntryFloatingArguments(&Imports->Signatures);
              Callee.setUserPrototypeCallees(&Imports->UserPrototypes);
            }
            Callee.setMIPSReturnFrameFacts(&Facts);
            try {
              const auto Converted =
                  Callee.convert(Body, Img.Arch, Img.abiFormat());
              if (Converted.SkippedSSA)
                return;
              if (Facts.UsesOnlyPrivateStack)
                PrivateStackLeaves.insert(Body.Entry);
              if (Facts.ReturnedWord !=
                  MIPSReturnFrameFacts::WordOrigin::Unknown)
                CalleeResults.emplace(Body.Entry, Facts.ReturnedWord);
            } catch (const LowToMedConversionError &) {
              // Keep the caller's original error for an unproved callee.
            }
          });
    }
    if (!ConfinedCallees.empty() || !CalleeResults.empty() ||
        !PrivateStackLeaves.empty()) {
      std::vector<size_t> Pending;
      for (size_t I = 0; I < Total; ++I)
        if (!Converted[I] && ConversionErrors[I] &&
            ((!ConfinedCallees.empty() && MIPSFrames[I].NeedsCallees) ||
             PrivateStackLeaves.contains(MIPSFrames[I].NeededStackTarget) ||
             CalleeResults.contains(MIPSFrames[I].NeededResultTarget))) {
          MIPSFrames[I].PrivateStackLeaves = &PrivateStackLeaves;
          MIPSFrames[I].ConfinedCallees = &ConfinedCallees;
          MIPSFrames[I].CalleeResults = &CalleeResults;
          Pending.push_back(I);
        }
      Reconvert(Pending);
    }
  }
  CompleteStackProofs();

  // Discover bounded incoming-stack leaves and x64 kernel word returns,
  // then reconvert only their definitions and exact callers. Call operands
  // must precede SSA; adding a C parameter after lowering loses the
  // caller's store and cannot restore the physical CALL return-address bias.
  if (Opts.usesSourceDeclarations() && supportsIncomingStackSources(Img) &&
      std::none_of(ConversionErrors.begin(), ConversionErrors.end(),
                   [](const auto &Error) { return Error.has_value(); })) {
    std::set<va_t> ExplicitCallTargets;
    for (const auto &[Caller, Sites] : SourceSites)
      for (const auto &[Site, Hint] : Sites)
        ExplicitCallTargets.insert(Hint.TargetAddress);
    std::set<va_t> Inferred;
    std::set<size_t> Affected;
    std::map<va_t, size_t> LocalDefinitions;
    for (size_t I = 0; I < Total; ++I) {
      const auto &Low = Result.LowFuncs[I];
      if (SourceCalleeHints.count(Low.Entry) ||
          ExplicitCallTargets.count(Low.Entry) ||
          Result.CallUserPrototypes.count(Low.Entry) ||
          Result.MedFuncs[I].AnalystStackFrame)
        continue;
      auto Hint = inferIncomingStackLeaf(Img, Low, Result.MedFuncs[I]);
      const bool CheckWord = !Hint && LinuxCalls && Img.Arch == Arch::X64;
      if (CheckWord)
        Hint = LinuxCalls->wordResult(Img, Low, Result.MedFuncs[I]);
      if (!Hint || (CheckWord && Dbg && Dbg->resolveFunction(Low.Entry)))
        continue;
      // A candidate must also pass the shared source-carrier binder before
      // any caller starts depending on its physical locations.
      MedFunc Bound = Result.MedFuncs[I];
      Bound.SourceTypeHint = *Hint;
      inferMedTypes(Bound, Img.Arch);
      if (!Bound.SourceParametersBound || !Bound.SourceTypeHint)
        continue;
      if (CheckWord)
        WordResults.insert(Low.Entry);
      SourceEntryHints.emplace(Low.Entry, *Hint);
      SourceCalleeHints.emplace(Low.Entry, std::move(*Hint));
      SourceHints.emplace(Low.Entry, &SourceEntryHints.at(Low.Entry));
      Inferred.insert(Low.Entry);
      LocalDefinitions.emplace(Low.Entry, I);
      Affected.insert(I);
    }
    // A register operand can have one exact local value without being a
    // static machine operand. Keep its original occurrence as the binding key;
    // numeric agreement alone never supplies a callee signature.
    std::vector<std::map<SourceCallOccurrenceKey, va_t>> CallTargets(Total);
    for (size_t I = 0; I < Total; ++I) {
      const auto &Low = Result.LowFuncs[I];
      CallTargets[I] = constantRegisterCallTargets(Low);
      for (const auto &Block : Low.Blocks)
        for (const auto &Op : Block.Ops)
          if (const auto Site = sourceCallOccurrenceKey(Op);
              Site && Site->Opcode == NdOp::CALL && Site->StaticTarget)
            CallTargets[I].emplace(*Site, *Site->StaticTarget);
    }
    // A separately selected cold continuation inherits the parent's
    // registers. If a co-selected logger still has a physical register
    // save area rather than va_start, retain those words before SSA.
    // Ordinary C callers have no such inherited bank: a spill in the
    // logger is not evidence of more arguments at a literal format.
    if (Img.Arch == Arch::X64 && Img.X86LinuxSites &&
        !Result.FormattedCalls.empty()) {
      llvm::DenseMap<va_t, bool> Variadic;
      llvm::SmallDenseSet<va_t, 8> PhysicalSites;
      for (size_t I = 0; I < Total; ++I) {
        if (!Img.X86LinuxSites->ColdParts.contains(Result.LowFuncs[I].Entry))
          continue;
        for (const auto &[Site, Target] : CallTargets[I]) {
          if (!Img.X86LinuxSites->Loggers.contains(Target) ||
              !Result.FormattedCalls.contains(Site.Instruction))
            continue;
          const auto Body = SourceCalleeFunctions.find(Target);
          if (Body == SourceCalleeFunctions.end())
            continue;
          auto [It, First] = Variadic.try_emplace(Target);
          if (First) {
            auto Probe = Result.MedFuncs[Body->second - Result.LowFuncs.data()];
            recoverX64LinuxVaList(Probe, Img);
            It->second = Probe.IsVariadic;
          }
          if (!It->second) {
            PhysicalSites.insert(Site.Instruction);
            Affected.insert(I);
          }
        }
      }
      for (va_t Site : PhysicalSites)
        Result.FormattedCalls.erase(Site);
    }
    std::set<va_t> OmittedTargets;
    for (const auto &Calls : CallTargets)
      for (const auto &[Site, Target] : Calls)
        if (!SourceCalleeFunctions.count(Target) &&
            !SourceCalleeHints.count(Target) &&
            !ExplicitCallTargets.count(Target) &&
            !Result.CallUserPrototypes.count(Target))
          OmittedTargets.insert(Target);
    for (auto &[Entry, Hint] :
         readIncomingStackCallees(Img, Result, OmittedTargets)) {
      SourceCalleeHints.emplace(Entry, std::move(Hint));
      Inferred.insert(Entry);
    }
    // An automatically declared input must be supplied by every caller in
    // this request. A partial/unwritten outgoing word is not a scalar value.
    // Withdraw the candidate as a unit rather than publish incompatible
    // definition and call signatures in a whole-module source projection.
    std::set<va_t> Unavailable;
    for (size_t I = 0; I < Total; ++I)
      for (const auto &[Site, Target] : CallTargets[I]) {
        if (!Inferred.count(Target))
          continue;
        SourceCallTypeHint Hint;
        Hint.Signature = SourceCalleeHints.at(Target);
        const auto Bias =
            sourceCallReturnAddressBias(&Img, Img.Arch, Site.Instruction);
        std::string Diagnostic;
        if (!Bias ||
            !sourceCallStackArgumentsDefined(Result.LowFuncs[I], Hint, Site,
                                             Img.Arch, *Bias, Diagnostic))
          Unavailable.insert(Target);
      }
    for (va_t Entry : Unavailable) {
      Inferred.erase(Entry);
      if (Img.Arch == Arch::X64)
        WordResults.erase(Entry);
      SourceCalleeHints.erase(Entry);
      SourceHints.erase(Entry);
      SourceEntryHints.erase(Entry);
      if (auto Local = LocalDefinitions.find(Entry);
          Local != LocalDefinitions.end())
        Affected.erase(Local->second);
    }
    for (size_t I = 0; I < Total && !Inferred.empty(); ++I)
      for (const auto &[Site, Target] : CallTargets[I]) {
        if (!Inferred.count(Target))
          continue;
        SourceCallTypeHint Hint;
        Hint.CallKind = SourceCallTypeHint::Kind::Native;
        Hint.TargetAddress = Target;
        Hint.TargetName = Img.Arch == Arch::X64 && WordResults.contains(Target)
                              ? SourceCalleeFunctions.at(Target)->Name
                              : Img.getFunctionNameAt(Target);
        Hint.Signature = SourceCalleeHints.at(Target);
        if (SourceSites[Result.LowFuncs[I].Entry]
                .try_emplace(Site, std::move(Hint))
                .second)
          Affected.insert(I);
      }
    const std::vector<size_t> Indices(Affected.begin(), Affected.end());
    CallReturns.clear();
    Reconvert(Indices);
    CompleteStackProofs();
  }

  // The workers have joined. Record every known refusal even when only
  // the first diagnostic is returned to the caller.
  std::map<size_t, std::string> Refused;
  for (size_t I = 0; I < Total; ++I)
    if (ConversionErrors[I])
      Refused.emplace(I, "LowIR to MedIR failed for " +
                             Result.LowFuncs[I].Name + ": " +
                             *ConversionErrors[I]);
  if (!applyMedIRRefusals(Result, Refused, refusalFailsRun(Opts))) {
    Result.MedFuncs.clear();
    return;
  }

  if (medStackProjection(Opts) == MedStackProjection::Source)
    med_calling_conv_detail::bindARMSourceHandlerFrames(Img, Result.MedFuncs);
  if (LinuxCalls && Img.X86LinuxSites && Opts.usesSourceDeclarations() &&
      Img.isELF() && !Img.IsRelocatable && Img.BytePatchRanges.empty() &&
      Img.getSectionByName(".debug_info") &&
      Img.getSectionByName(".debug_aranges"))
    retainInlineWordBitReads(Img, Result);
  if (Img.Arch == Arch::SPU &&
      medStackProjection(Opts) == MedStackProjection::Source)
    spu::recoverPackedArguments(Result.MedFuncs);
  recordMedIRVerification(Result, "pipeline-med-final");

  [[maybe_unused]] auto Elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - Phase2Start)
          .count();
  LLVM_DEBUG(llvm::dbgs() << "pipeline: LowIR -> MedIR took " << Elapsed
                          << "ms (" << Result.MedFuncs.size()
                          << " functions)\n");
}

} // namespace neverd

neverd::PipelineResult neverd::Pipeline::rebuildSourceCalls(
    const BinaryImage &Img, const PipelineOptions &Opts,
    const PipelineResult &Original, DebugContext *Dbg) {
  PipelineResult Result;
  if (Opts.usesMachineMedIR() ||
      (Opts.SourceCallSiteHints.empty() && Opts.SourceStackFrames.empty())) {
    Result.Error =
        "Call-site declarations require an explicit private source variant";
    return Result;
  }
  Result.SourceImage = &Img;
  for (const auto &Function : Original.LowFuncs)
    if (Opts.OnlyFunctionEntries.count(Function.Entry))
      Result.LowFuncs.push_back(Function);
  if (Result.LowFuncs.empty()) {
    Result.Error = "The original machine operations are unavailable";
    return Result;
  }
  copyCallSignatureFacts(Original, Result);
#define COPY_SOURCE_FACT(Field) Result.Field = Original.Field
  COPY_SOURCE_FACT(CallDispatchThunks);
  COPY_SOURCE_FACT(CallArgumentForwarders);
  COPY_SOURCE_FACT(CallEntryStackPops);
  COPY_SOURCE_FACT(CallRegisterLeaves);
  COPY_SOURCE_FACT(CallArgumentTransfers);
  COPY_SOURCE_FACT(CallVariadicFrom);
  COPY_SOURCE_FACT(HandlerArguments);
  COPY_SOURCE_FACT(FormattedCalls);
  COPY_SOURCE_FACT(SharedFormattedCalls);
  COPY_SOURCE_FACT(OmittedCallees);
  COPY_SOURCE_FACT(CallFloatReturns);
  COPY_SOURCE_FACT(SEHWritableImageRanges);
  COPY_SOURCE_FACT(StackProbeIndex);
#undef COPY_SOURCE_FACT
  Result.Success = true;
  buildMedIR(Img, Opts, Result, Dbg);
  if (!Result.Success || Result.MedIRVerifierFailures) {
    Result.Success = false;
    return Result;
  }
  buildHighIR(Img, Opts, Result, Dbg);
  return Result;
}
