//===- CFGBuilderInsn.cpp - Instruction classification and rewriting -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Per-instruction classification and control-flow rewriting: setting the
/// branch/call/return flags from an instruction's lifted ops, recognizing a
/// direct branch to another function or a no-return libc call, and rewriting
/// direct and indirect tail calls into an explicit call + return pair so ABI
/// recovery sees the arguments set up before the branch.
///
/// See CFGBuilder.cpp for the exploration that drives this classification.
///
//===----------------------------------------------------------------------===//

#include "IndirectJumpScope.h"
#include "IndirectTailFrame.h"
#include "InstructionConstants.h"
#include "LowInstructionSlice.h"
#include "X86/LinuxPatchSites.h"
#include "jumptable/JumpTableResolverDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/DirectTailCall.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/GoInlinedRoutine.h"
#include "neverd/ir/low/LowInstructionOperations.h"
#include "neverd/ir/low/X86/X86LinuxRetpoline.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/NoReturnLoadedTarget.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>

namespace neverd {

namespace {

// A cartridge's fixed literal loader or ADR followed by BX can name a
// routine in the other state. Reachability alone cannot justify rewriting
// the branch: its register must be defined in the same basic block.
static std::optional<va_t> fixedARMExchange(const BinaryImage &Img,
                                            const LowBlock &Block) {
  if (Block.Ops.empty())
    return std::nullopt;
  const LowOp &Jump = Block.Ops.back();
  if (Jump.Opcode != NdOp::INDIR_BR || Jump.NumInputs != 1)
    return std::nullopt;
  const auto Mode = Img.instructionModeAt(Jump.Addr);
  if (!Mode)
    return std::nullopt;
  const bool Thumb = *Mode == InstructionMode::Thumb;
  const unsigned Width = Thumb ? arm::kThumbInsnSize : arm::kInsnSize;
  if (Jump.Addr < Block.StartAddr + Width)
    return std::nullopt;
  const auto *Bytes = Img.readVA(Jump.Addr, Width);
  if (!Bytes || !(Thumb ? branch::ThumbBranchExchangeRegister.matches(
                              readLE<uint16_t>(Bytes))
                        : branch::ArmBranchExchangeRegister.matches(
                              readLE<uint32_t>(Bytes))))
    return std::nullopt;

  // The target may also be reachable from another site. Do not use
  // that evidence to turn a predicated producer into an unconditional one.
  const va_t Producer = Jump.Addr - Width;
  if (Img.instructionModeAt(Producer) != Mode)
    return std::nullopt;
  if (!Thumb) {
    const auto *Word = Img.readVA(Producer, Width);
    if (!Word || branch::ArmCondition.extract(readLE<uint32_t>(Word)) !=
                     branch::ArmConditionAlways)
      return std::nullopt;
  }
  InstructionConstants Known;
  for (const LowOp &Op : Block.Ops) {
    if (Op.Addr != Producer)
      continue;
    if (Op.Opcode == NdOp::LOAD) {
      const auto Memory = lowMemoryOperands(Op);
      if (!Memory.Complete || !Memory.Address ||
          Memory.AccessSize != sizeof(uint32_t) ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return std::nullopt;
      const auto At = Known.of(*Memory.Address);
      if (!At || *At % sizeof(uint32_t) ||
          !Img.readOnlyAfterRelocations(*At, sizeof(uint32_t)))
        return std::nullopt;
      const auto *Value = Img.readVA(*At, sizeof(uint32_t));
      if (!Value)
        return std::nullopt;
      LowOp Literal;
      Literal.Opcode = NdOp::COPY;
      Literal.Output = Op.Output;
      Literal.addInput(NdVar::cst(readLE<uint32_t>(Value), sizeof(uint32_t)));
      Known.note(Literal);
    } else {
      Known.note(Op);
    }
  }
  if (const auto Pointer = Known.of(Jump.Inputs[0])) {
    const va_t Target = clearThumbBit(*Pointer);
    const InstructionMode State =
        (*Pointer & 1u) ? InstructionMode::Thumb : InstructionMode::ARM;
    if (Img.ARMVeneerTargets.count(Target) &&
        Img.instructionModeAt(Target) == State)
      return Target;
  }
  return std::nullopt;
}

} // namespace

//===----------------------------------------------------------------------===//
// convertIndirectTailCalls — model `bx reg`/`br reg`/`jmp *reg` (function
// pointer, not a jump table) as an indirect call + return.
//===----------------------------------------------------------------------===//

void CFGBuilder::convertIndirectTailCalls(LowFunc &Func) {
  if (!CurrentImg)
    return;
  const bool NeedsFrameGuard =
      CurrentImg->Arch == Arch::AArch64 || CurrentImg->Arch == Arch::X64;
  // Coverage is published on LowFunc later in build(), so consult the current
  // decode/lift account before granting a reaching-state condition here. An
  // unsupported instruction's effects are unknown. On x86-64 a decode failure
  // or a path leaving the image only ends that path, which then reaches no
  // branch; the AArch64 proof keeps its stricter account.
  const bool FrameProofAdmitted =
      NeedsFrameGuard && UnsupportedInstructionAddresses.empty() &&
      (CurrentImg->Arch != Arch::AArch64 ||
       (DecodeFailureAddresses.empty() && TruncatedPathAddresses.empty()));
  // The proof reads Func, which the loop leaves as it is until the blocks are
  // rebuilt after it, so it runs once a candidate first asks.  Most functions
  // have no candidate.
  ExceptionAddressRange OwnedCode;
  if (AuthoritativeCurrentFuncRange)
    OwnedCode = {AuthoritativeCurrentFuncRange->first,
                 AuthoritativeCurrentFuncRange->second};
  std::optional<std::set<va_t>> RestoredFrames;
  auto Restored = [&](va_t Addr) {
    if (!RestoredFrames) {
      if (!FrameProofAdmitted)
        RestoredFrames.emplace();
      else if (CurrentImg->Arch == Arch::AArch64) {
        ExceptionAddressRange Delimited;
        if (KnownFuncEntries) {
          const auto Next = KnownFuncEntries->upper_bound(Func.Entry);
          Delimited = {Func.Entry,
                       Next != KnownFuncEntries->end() ? *Next : InvalidVA};
        }
        RestoredFrames = restoredAArch64IndirectTailFrames(
            Func, CurrentImg->abiFormat(), OwnedCode,
            limits::kMaxIndirectTailFrameWork, CurrentImg, Delimited);
      } else
        RestoredFrames = restoredX64IndirectTailFrames(
            Func, *CurrentImg, OwnedCode, limits::kMaxIndirectTailFrameWork);
    }
    return RestoredFrames->count(Addr) != 0;
  };
  // The other machines have no such proof. There a candidate only has to break
  // no rule that every tail call keeps.
  std::optional<std::set<va_t>> JumpsWithin;
  auto StaysWithin = [&](va_t Addr) {
    if (!JumpsWithin)
      JumpsWithin =
          indirectJumpsWithin(Func, *CurrentImg, OwnedCode, KnownFuncEntries,
                              addressTakenLabels(*CurrentImg));
    return JumpsWithin->count(Addr) != 0;
  };
  // Retain a displaced, indexed word even when the GP, table bytes or
  // selector cannot be authenticated. Adding an arbitrary load to GP alone
  // says nothing about the presence of an indexed table.
  if (isMIPS(CurrentImg->Arch))
    for (const auto &Block : Func.Blocks) {
      if (Block.Ops.empty() || Block.Ops.back().Opcode != NdOp::INDIR_BR)
        continue;
      auto It = Insns.find(Block.Ops.back().Addr);
      if (It == Insns.end() || !It->second.JumpTableTargets.empty())
        continue;
      const auto IndexedOffset = [&](const std::vector<LowOp> &Ops) {
        const int At = mipsGPRelativeLoad(Ops, CurrentImg->Arch,
                                          CurrentImg->getPointerSize(),
                                          getInsnAlignment());
        if (At < 0 || !Ops[At].NumInputs)
          return false;
        const LowOp &Read = Ops[At];
        const auto &Address = Read.Inputs[Read.NumInputs >= 2 ? 1 : 0];
        uint64_t Base, Index, Disp;
        bool Scaled;
        return analyzeTableLoadAddr(Ops, At - 1, Address, Base, Index, Scaled,
                                    Disp) &&
               Scaled && Disp;
      };
      if (IndexedOffset(Block.Ops) ||
          IndexedOffset(collectPathOps(Block.StartAddr, It->first)))
        It->second.IsTableBranch = true;
    }
  std::map<va_t, va_t> Exchanges;
  if (CurrentImg->Arch == Arch::ARM &&
      CurrentImg->Format == BinaryFormat::Raw &&
      CurrentImg->ARMReachabilityConstrained &&
      !CurrentImg->ARMVeneerTargets.empty())
    for (const LowBlock &Block : Func.Blocks)
      if (const auto Target = fixedARMExchange(*CurrentImg, Block))
        Exchanges.emplace(Block.Ops.back().Addr, *Target);
  bool Changed = false;
  for (auto &[Addr, Rec] : Insns) {
    // A lack of jump-table targets alone cannot establish a tail call. An
    // AArch64 candidate must also restore its incoming SP and link word on
    // every reaching path, and an x86-64 candidate its incoming RSP. Existing
    // table identity/quarantine guards still own dispatch classification;
    // this frame condition supplies no callee ABI.
    if (!Rec.IsBranch || !Rec.IsIndirect || Rec.IsCall || Rec.IsRet ||
        Rec.IsCond || Rec.IsTableBranch || Rec.RejectedScalarBranch ||
        Rec.RejectedComputedTargets || !Rec.JumpTableTargets.empty() ||
        (NeedsFrameGuard && !Restored(Addr)) ||
        EverPublishedJumpTableBranches.count(Addr) ||
        LostValidatedJumpTableBranches.count(Addr) ||
        StackTableEvidenceIncompleteBranches.count(Addr) ||
        FrameLabelTableSources.count(Addr) ||
        IndexDomainEvidenceIncompleteBranches.count(Addr) ||
        IncompleteBranchMarkerEvidenceIncomplete ||
        ((finiteGOTOFFGroupClaimed() || finiteAbsoluteGroupClaimed()) &&
         guardedGroupContains(Addr)) ||
        ValidatedPhysicalJumpTableBranches.count(Addr) ||
        AmbiguousI386GOTPCBranches.count(Addr) ||
        PendingAmbiguousI386GOTPCBranches.count(Addr) ||
        (PreservePotentialJumpTableBranches &&
         PotentialJumpTableBranches.count(Addr)) ||
        (UnsafeJumpTableBranches && UnsafeJumpTableBranches->count(Addr)) ||
        (!NeedsFrameGuard && StaysWithin(Addr)))
      continue;
    if (const auto Exchange = Exchanges.find(Addr);
        Exchange != Exchanges.end() && isTailCallTarget(Exchange->second)) {
      Rec.BranchTarget = Exchange->second;
      Rec.TargetMode = CurrentImg->instructionModeAt(Exchange->second) ==
                               InstructionMode::Thumb
                           ? LowInstructionTargetMode::Thumb
                           : LowInstructionTargetMode::ARM;
      rewriteAsTailCall(Rec);
    } else {
      rewriteAsIndirectTailCall(Rec);
    }
    Changed = true;
  }
  if (Changed)
    rebuildBlocks(Func);
}

//===----------------------------------------------------------------------===//
// classifyInsn — set control-flow flags from decoded ops
//===----------------------------------------------------------------------===//

void CFGBuilder::classifyInsn(InsnRecord &Rec) {
  const std::optional<uint64_t> ReturnImmediate = Rec.Immediate;
  std::optional<uint64_t> BranchImmediate;
  std::optional<uint64_t> CallImmediate;
  for (auto &Op : Rec.Ops) {
    switch (Op.Opcode) {
    case NdOp::BRANCH:
      Rec.IsBranch = true;
      if (Op.NumInputs >= 1 && Op.Inputs[0].isConst()) {
        Rec.BranchTarget = Op.Inputs[0].Offset;
        BranchImmediate = Op.Inputs[0].Offset;
      }
      break;
    case NdOp::COND_BR:
      Rec.IsBranch = true;
      Rec.IsCond = true;
      if (Op.NumInputs >= 1 && Op.Inputs[0].isConst()) {
        Rec.BranchTarget = Op.Inputs[0].Offset;
        BranchImmediate = Op.Inputs[0].Offset;
      }
      break;
    case NdOp::INDIR_BR:
      Rec.IsBranch = true;
      Rec.IsIndirect = true;
      break;
    case NdOp::CALL:
      Rec.IsCall = true;
      if (Op.NumInputs >= 1 && Op.Inputs[0].isConst()) {
        CallTargets.insert(
            CurrentImg ? CurrentImg->ppc64GlobalEntry(Op.Inputs[0].Offset)
                       : Op.Inputs[0].Offset);
        CallImmediate = Op.Inputs[0].Offset;
      }
      break;
    case NdOp::INDIR_CALL:
      Rec.IsCall = true;
      Rec.IsIndirect = true;
      break;
    case NdOp::RETURN:
      Rec.IsRet = true;
      break;
    default:
      break;
    }
  }

  Rec.IsInstructionGuard = detail::hasInstructionGuard(
      Rec.Ops, Rec.Addr + Rec.Size, Rec.DelaySlot.has_value());

  // Preserve the immediate encoded by the guest instruction, not a synthetic
  // conditional guard the ARM lifter emitted around a register call/return.
  if (Rec.IsCall)
    Rec.Immediate = Rec.IsIndirect ? std::nullopt : CallImmediate;
  else if (Rec.IsRet)
    Rec.Immediate = ReturnImmediate;
  else if (Rec.IsBranch)
    Rec.Immediate = Rec.IsIndirect ? std::nullopt : BranchImmediate;
  else
    Rec.Immediate.reset();
}

bool CFGBuilder::resolveConstantIndirectBranch(const BinaryImage &Img,
                                               uint32_t InsnId,
                                               InsnRecord &Rec) {
  // BX PC at a word boundary crosses the two-byte padding and
  // continues in ARM state. This is a local edge, not a new routine.
  if (Img.Arch == Arch::ARM && Img.Format == BinaryFormat::Raw &&
      Img.ARMReachabilityConstrained && Rec.Mode == InstructionMode::Thumb &&
      InsnId == ARM_INS_BX && Rec.IsBranch && Rec.IsIndirect && !Rec.IsCall &&
      !Rec.IsCond && Rec.Addr % arm::kInsnSize == 0 &&
      Rec.Size == arm::kThumbInsnSize) {
    const auto *Bytes = Img.readVA(Rec.Addr, Rec.Size);
    const va_t Target = Rec.Addr + branch::ThumbPCOffset;
    if (Bytes &&
        branch::ThumbBranchExchangePC.matches(readLE<uint16_t>(Bytes)) &&
        Img.instructionModeAt(Target) == InstructionMode::ARM &&
        Img.isCodeRange(Target, arm::kInsnSize)) {
      for (LowOp &Op : Rec.Ops) {
        if (Op.Opcode != NdOp::INDIR_BR || Op.NumInputs != 1)
          continue;
        Op.Opcode = NdOp::BRANCH;
        Op.Inputs[0] = NdVar::cst(Target, sizeof(uint32_t));
        Rec.IsIndirect = false;
        Rec.BranchTarget = Target;
        Rec.TargetMode = LowInstructionTargetMode::ARM;
        return true;
      }
    }
  }
  // This exact A32 veneer reads the adjacent immutable literal into PC.
  // Decode its file-backed target as a direct edge so a patched entry can be
  // analyzed again, including a Thumb target selected by pointer bit 0.
  if (Img.Arch == Arch::ARM && Rec.Mode == InstructionMode::ARM &&
      InsnId == ARM_INS_LDR && Rec.IsBranch && Rec.IsIndirect && !Rec.IsCall &&
      !Rec.IsCond) {
    const auto Bytes =
        readImmutableCodeBytes(Img, Rec.Addr, arm::kLdrPCTrampLen);
    if (Bytes && readLE<uint32_t>(Bytes->data()) == arm::kLdrPC) {
      const uint32_t TaggedTarget =
          readLE<uint32_t>(Bytes->data() + arm::kInsnSize);
      const va_t Target = clearThumbBit(TaggedTarget);
      const InstructionMode TargetMode =
          (TaggedTarget & 1u) ? InstructionMode::Thumb : InstructionMode::ARM;
      if (Img.hasExecutableCodeOwnerAt(Target, ExecutableCodeOwners) &&
          Img.instructionModeAt(Target, TargetMode) == TargetMode) {
        for (LowOp &Op : Rec.Ops) {
          if (Op.Opcode != NdOp::INDIR_BR || Op.NumInputs < 1)
            continue;
          Op.Opcode = NdOp::BRANCH;
          Op.Inputs[0] = NdVar::cst(Target, 4);
          Rec.IsIndirect = false;
          Rec.BranchTarget = Target;
          Rec.TargetMode = TargetMode == InstructionMode::Thumb
                               ? LowInstructionTargetMode::Thumb
                               : LowInstructionTargetMode::ARM;
          return true;
        }
      }
    }
  }

  // Only AArch64 RET with an explicit non-LR register is lifted as INDIR_BR
  // for this purpose.  Folding an ordinary BR/jump here can sample a dynamic
  // table load at its default index and collapse a real jump table to one arm.
  if (Img.Arch != Arch::AArch64 || InsnId != AARCH64_INS_RET || !Rec.IsBranch ||
      !Rec.IsIndirect || Rec.IsCall || Rec.IsCond)
    return false;

  for (LowOp &Op : Rec.Ops) {
    if (Op.Opcode != NdOp::INDIR_BR || Op.NumInputs < 1 ||
        !Op.Inputs[0].isReg())
      continue;

    const uint16_t TargetSize = Op.Inputs[0].Size;
    auto Target = foldRegConstant(Img, Rec, Op.Inputs[0].Offset);
    if (!Target)
      return false;
    if (!Img.hasExecutableCodeOwnerAt(*Target, ExecutableCodeOwners) ||
        (*Target % getInsnAlignment()) != 0)
      return false;

    Op.Opcode = NdOp::BRANCH;
    Op.Inputs[0] = NdVar::cst(*Target, TargetSize);
    Rec.IsIndirect = false;
    Rec.BranchTarget = *Target;
    return true;
  }
  return false;
}

LowInstructionBoundary
CFGBuilder::makeInstructionBoundary(const InsnRecord &Rec,
                                    uint64_t FirstOp) const {
  LowInstructionBoundary Boundary;
  Boundary.Address = Rec.Addr;
  Boundary.Size = Rec.Size;
  Boundary.FirstOp = FirstOp;
  Boundary.OpCount = static_cast<uint64_t>(Rec.Ops.size());
  Boundary.Mode = Rec.Mode;
  Boundary.Immediate = Rec.Immediate;
  Boundary.TargetMode = Rec.TargetMode;
  Boundary.DelaySlot = Rec.DelaySlot;

  auto AddFlag = [&](bool Set, LowInstructionControlFlag Flag) {
    if (Set)
      Boundary.ControlFlags |= Flag;
  };

  if (Rec.IsOpaqueTerminator) {
    Boundary.Control = LowInstructionControl::Terminator;
    Boundary.ControlFlags = LowInstructionControlFlag::Terminator;
    AddFlag(Rec.IsResumableTerminator, LowInstructionControlFlag::Resumable);
    // A fatal linked BUG leaves UD2 visible. Only its validated record
    // allows the all-path callee proof to stop here.
    const bool FatalBug = CurrentImg && CurrentImg->X86LinuxSites &&
                          isX86Ud2(Rec.Ops, Rec.Size) &&
                          x86LinuxBugAt(*CurrentImg, Rec.Addr,
                                        CurrentImg->X86LinuxSites->FatalBugs);
    AddFlag(!Rec.IsResumableTerminator &&
                (FatalBug || isNoReturnBreakpoint(Rec.Ops, Rec.Mode, Rec.Size)),
            LowInstructionControlFlag::NoReturn);
    return Boundary;
  }

  AddFlag(Rec.IsBranch, LowInstructionControlFlag::Branch);
  AddFlag(Rec.IsCond, LowInstructionControlFlag::Conditional);
  AddFlag(Rec.IsCall, LowInstructionControlFlag::Call);
  AddFlag(Rec.IsRet, LowInstructionControlFlag::Return);
  AddFlag(Rec.IsIndirect, LowInstructionControlFlag::Indirect);
  AddFlag(Rec.IsNoReturnCall, LowInstructionControlFlag::NoReturn);
  AddFlag(Rec.IsInstructionGuard, LowInstructionControlFlag::InstructionGuard);

  if (Rec.IsCall && Rec.IsRet)
    Boundary.Control = LowInstructionControl::TailCall;
  else if (Rec.IsBranch && Rec.IsCond && Rec.IsRet)
    Boundary.Control = LowInstructionControl::ConditionalReturn;
  else if (Rec.IsBranch && Rec.IsCond && Rec.IsCall)
    Boundary.Control = LowInstructionControl::ConditionalCall;
  else if (Rec.IsBranch)
    Boundary.Control = LowInstructionControl::Branch;
  else if (Rec.IsCall)
    Boundary.Control = LowInstructionControl::Call;
  else if (Rec.IsRet)
    Boundary.Control = LowInstructionControl::Return;
  return Boundary;
}

//===----------------------------------------------------------------------===//
// isTailCallTarget / rewriteAsTailCall — model `jmp other_func` as call + ret
//===----------------------------------------------------------------------===//

bool CFGBuilder::hasFunctionSymbolAtIndexed(const BinaryImage &Img, va_t Addr) {
  if (!Img.isFunctionEntryCandidateAt(Addr))
    return false;
  if (FunctionSymbolIndexImage != &Img ||
      FunctionSymbolIndexData != Img.Symbols.data() ||
      FunctionSymbolIndexCount != Img.Symbols.size()) {
    FunctionSymbolIndex.clear();
    for (const Symbol &Sym : Img.Symbols)
      if (Sym.IsFunc)
        FunctionSymbolIndex.push_back(
            normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode));
    std::sort(FunctionSymbolIndex.begin(), FunctionSymbolIndex.end());
    FunctionSymbolIndexImage = &Img;
    FunctionSymbolIndexData = Img.Symbols.data();
    FunctionSymbolIndexCount = Img.Symbols.size();
  }
  return std::binary_search(FunctionSymbolIndex.begin(),
                            FunctionSymbolIndex.end(),
                            normalizeCodeAddress(Addr, Img.Arch, Img.Mode));
}

std::optional<X86LinuxPreemptThunk>
x86LinuxPreemptThunk(const BinaryImage &Image, va_t Start, va_t Branch) {
  constexpr uint8_t Save32[] = {0x50, 0x51, 0x52};
  constexpr uint8_t Restore32[] = {0x5a, 0x59, 0x58};
  // arch/x86/entry/thunk_64.S: frame, caller-saves, call, shared
  // restoration epilogue. The short jump must reach the verified pops.
  constexpr uint8_t Save64[] = {0x55, 0x48, 0x89, 0xe5, 0x57, 0x56,
                                0x52, 0x51, 0x50, 0x41, 0x50, 0x41,
                                0x51, 0x41, 0x52, 0x41, 0x53};
  constexpr uint8_t Restore64[] = {0x41, 0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41,
                                   0x58, 0x58, 0x59, 0x5a, 0x5e, 0x5f, 0x5d};
  const bool Wide = Image.Arch == Arch::X64;
  constexpr unsigned CallBytes = 5;
  if ((!Wide && Image.Arch != Arch::X86) || !Image.isELF() ||
      (Branch != InvalidVA &&
       (!Wide || Branch - Start != sizeof(Save64) + CallBytes)))
    return std::nullopt;
  const auto Save = Wide ? llvm::ArrayRef(Save64) : llvm::ArrayRef(Save32);
  const auto Restore =
      Wide ? llvm::ArrayRef(Restore64) : llvm::ArrayRef(Restore32);
  const size_t Prefix = Save.size() + CallBytes;
  const size_t Length = Prefix + (Wide ? 2 : 0);
  const auto *Body = Image.readVA(Start, Length);
  if (!Body || (Wide && Body[Prefix] != 0xeb) ||
      !std::equal(Save.begin(), Save.end(), Body) ||
      !Image.isCodeRange(Start, Length) || Image.hasBytePatchIn(Start, Length))
    return std::nullopt;
  const auto Call =
      decodeDirectBranch(Image.Arch, Image.Mode, Body + Save.size(), CallBytes,
                         Start + Save.size(), {.Calls = true});
  if (!Call || !Call->target())
    return std::nullopt;
  const auto *S = Image.findSymbolAt(*Call->target());
  if (!S || !S->IsFunc || S->Origin != NameOrigin::Stated ||
      S->IsBoundaryGuess || S->IsSection ||
      (S->Name != "preempt_schedule" &&
       S->Name != "preempt_schedule_notrace") ||
      !Image.isCodeAddress(S->Addr) || Image.functionHasBytePatch(S->Addr))
    return std::nullopt;
  va_t Exit = Start + Prefix;
  if (Wide) {
    const DirectBranch Jump{.Address = Exit,
                            .Base = Exit + 2,
                            .Displacement =
                                static_cast<int8_t>(Body[Prefix + 1])};
    const auto Target = Jump.target();
    if (!Target)
      return std::nullopt;
    Exit = *Target;
  }
  const auto *Tail = Image.readVA(Exit, Restore.size());
  if (!Tail || !Image.isCodeRange(Exit, Restore.size()) ||
      Image.hasBytePatchIn(Exit, Restore.size()) ||
      !std::equal(Restore.begin(), Restore.end(), Tail) ||
      !isX86LinuxPlainReturn(Image, Exit + Restore.size()))
    return std::nullopt;
  return X86LinuxPreemptThunk{S->Name, Exit};
}

bool isX86LinuxPreemptDefinition(const BinaryImage &Image, va_t Entry,
                                 llvm::StringRef Name) {
  if (Name != "preempt_schedule_thunk" &&
      Name != "preempt_schedule_notrace_thunk")
    return false;
  // thunk_32.S uses a code label (STT_NOTYPE), not necessarily STT_FUNC.
  const auto *S = Image.findSymbolAt(Entry);
  if (!S || S->Name != Name || S->IsSection || S->IsBoundaryGuess ||
      S->Origin != NameOrigin::Stated || !S->Size ||
      !Image.isCodeRange(Entry, S->Size) || Image.functionHasBytePatch(Entry))
    return false;
  const auto Thunk = x86LinuxPreemptThunk(Image, Entry);
  return Thunk && Name.consume_back("_thunk") && Thunk->Scheduler == Name;
}

// Per-register labels inside a linked Linux retpoline array can be
// unsized STT_NOTYPE, without a function range or an unwind record. Require
// the local call over the complete speculation stop and a full-width GPR
// store to [SP] followed by a proved plain return. The interior-call proof
// still checks both physical stack slots, including when a wrapper reaches
// this sequence by a jump.
std::optional<uint64_t> x86LinuxRetpolineRegister(const BinaryImage &Img,
                                                  va_t Site, va_t Store) {
  constexpr uint8_t Loop[] = {0xf3, 0x90, 0x0f, 0xae, 0xe8, 0xeb, 0xf9};
  if (!Img.isELF() || (Img.Arch != Arch::X64 && Img.Arch != Arch::X86) ||
      (Store != InvalidVA && Store != Site + 6 &&
       Store != Site + 5 + sizeof(Loop)))
    return std::nullopt;
  const auto *Call = Img.readVA(Site, 5);
  if (!Call || Call[0] != 0xe8)
    return std::nullopt;
  const auto Gap = readLE<uint32_t>(Call + 1);
  if ((Gap != 1 && Gap != sizeof(Loop)) ||
      (Store != InvalidVA && Store != Site + 5 + Gap))
    return std::nullopt;
  const bool Wide = Img.Arch == Arch::X64;
  const unsigned Length = 5 + Gap + (Wide ? 4 : 3);
  Call = Img.readVA(Site, Length);
  if (!Call ||
      (Gap == 1 ? Call[5] != 0xcc
                : !std::equal(std::begin(Loop), std::end(Loop), Call + 5)))
    return std::nullopt;
  // REX.W, optional REX.R, MOV [SP], r; ModRM and SIB exclude a base
  // other than SP, an index, segment overrides and displacements.
  const auto *Mov = Call + Length - 3;
  if ((Wide && (Mov[-1] & 0xfb) != 0x48) || Mov[0] != 0x89 ||
      (Mov[1] & 0xc7) != 0x04 || Mov[2] != 0x24 ||
      !Img.isCodeRange(Site, Length) || Img.hasBytePatchIn(Site, Length) ||
      !isX86LinuxPlainReturn(Img, Site + Length))
    return std::nullopt;
  const unsigned Number = ((Mov[1] >> 3) & 7) + (Wide && (Mov[-1] & 4) ? 8 : 0);
  return x86reg::generalReg(Number);
}

bool CFGBuilder::isTailCallTarget(va_t Target,
                                  bool IncludeBoundaryGuesses) const {
  if (Target == InvalidVA || Target == CurrentFuncEntry)
    return false;
  if (CurrentImg)
    if (va_t Global = CurrentImg->ppc64GlobalEntry(Target); Global != Target)
      return Global != CurrentFuncEntry;
  // ObjectExterns owns undefined callable identities separately from executable
  // veneers and IAT storage. A relocated direct branch to one is an external
  // tail call even though no instruction bytes are allocated for that callee.
  if (CurrentImg && CurrentImg->ObjectExternFunctionEntries.count(Target))
    return true;
  if (CurrentImg && !CurrentImg->isFunctionEntryCandidateAt(Target))
    return false;
  // A Go function's interior begins none (goInsideRecordedFunction): a jump
  // to a jump-table case label stays inside the function.
  if (CurrentImg && goInsideRecordedFunction(*CurrentImg, Target))
    return false;
  // A selected-function run may omit other function symbols from its work
  // set. An explicit transfer to such a symbol still names a tail callee.
  // Symbol identity alone must not stop ordinary fallthrough exploration:
  // x86 call-next/POP retains its architectural push even at a named address.
  const bool FunctionEntry =
      isKnownFunctionEntry(Target) ||
      (CurrentImg && CurrentImg->hasFunctionSymbolAt(
                         Target, ExecutableCodeOwners, IncludeBoundaryGuesses));
  // Unsized register labels need not be in the function index. Let
  // the thunk own its pushed PC, not the wrapper which jumps to it.
  if ((FunctionEntry || (CurrentImg && CurrentImg->X86LinuxSites &&
                         x86LinuxRetpolineRegister(*CurrentImg, Target))) &&
      !isCurrentExceptionalEntry(Target) && !isCurrentOwnedFragment(Target))
    return true;
  // A direct branch landing on a registered import veneer is a tail call to
  // that external function.  Without this the veneer is followed and inlined
  // into the caller as an untyped indirect call, dropping import identity and
  // ABI.  BinaryImage resolves both the format-native IAT address and exact
  // executable stubs, so this also covers COFF thunks whose IATAddr stays a
  // data slot.
  if (CurrentImg && (CurrentImg->PPC32PLTGOTDisplacements.contains(Target) ||
                     CurrentImg->findImportAt(Target)))
    return true;
  return false;
}

bool calleeNeverReturns(const BinaryImage &Img, va_t Target,
                        const libc::NoReturnTargetIndex *Names,
                        const NoReturnCalleeProver *Prover, unsigned Depth) {
  if (const auto Stated = Img.userNoReturnAt(Target))
    return *Stated;
  if (libc::isNoReturnTarget(Img, Target, Names))
    return true;
  return Prover && Img.hasExecutableCodeOwnerAt(Target) &&
         Prover->mayNeverReturn(Target) && Prover->neverReturns(Target, Depth);
}

bool CFGBuilder::isNoReturnCall(const InsnRecord &Rec) const {
  if (!CurrentImg)
    return false;
  // A compiler places nothing after a call that cannot return where it is
  // made, such as error(3) with a constant nonzero status: a call that ends
  // its function's own code range does not return, whatever the callee.
  const va_t Next = Rec.Addr + Rec.Size;
  if (Rec.IsIndirect && !Rec.IsCond && CurrentImg->AArch64LinuxKernel &&
      CurrentImg->AArch64LinuxKernel->transfersToHost(
          *CurrentImg, CurrentFuncEntry, Rec.Addr))
    return true;
  if (codeRangeEndsAt(Rec.Addr, Next))
    return true;
  // Older kernel Images omit the nVHE function symbols. A call into the
  // identity map may transfer control to a continuation instead of LR.
  // Do not absorb the following independently called, signed frame as
  // fallthrough. Keep the indirect call and its actual register arguments.
  if (Rec.IsIndirect && !Rec.IsCond && CurrentImg->AArch64LinuxKernel &&
      CallTargets.contains(Next) && !isCurrentOwnedCode(Next) &&
      !BlockStarts.contains(Next) && !CurrentImg->hasBytePatchIn(Next, 8)) {
    const auto &Kernel = *CurrentImg->AArch64LinuxKernel;
    const auto *Code = CurrentImg->readVA(Next, 8);
    if (Code && Kernel.UnnamedHypROData.second &&
        readLE<uint32_t>(Code) == 0xd503233f &&
        isAArch64FramePushWord(readLE<uint32_t>(Code + 4))) {
      // Other linker symbols (in particular __hyp_stub_vectors) can
      // lie inside .hyp.text.
      bool InHypText = false;
      for (const auto &[Address, Symbol] : Kernel.LinkerAddresses) {
        if (Symbol.Name == "__hyp_text_start")
          InHypText = Address <= Rec.Addr;
        else if (Symbol.Name == "__hyp_text_end" && InHypText && Next < Address)
          return true;
      }
    }
  }
  va_t Target = InvalidVA;
  for (const auto &Op : Rec.Ops) {
    if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
        Op.Inputs[0].isConst()) {
      Target = Op.Inputs[0].Offset;
      break;
    }
    // x86 lifts `call [slot]` as an INDIR_CALL of the slot address. Only the
    // import binding or a proved immutable code pointer can name its target.
    if (Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs >= 1 &&
        Op.Inputs[0].isConst()) {
      return libc::isNoReturnLoadedTarget(*CurrentImg, Op.Inputs[0].Offset,
                                          NoReturnTargets);
    }
  }
  if (Target == InvalidVA)
    return false;
  // What the user states of the callee decides over its name and a proof.
  if (const auto Stated = CurrentImg->userNoReturnAt(Target))
    return *Stated;
  // Go's stack growth resumes the caller at the call's return address,
  // though the growth routine's own code ends in a trap.
  if (goCallResumesAfter(*CurrentImg, Target))
    return false;
  if (libc::isNoReturnTarget(*CurrentImg, Target, NoReturnTargets))
    return true;
  // An internal callee needs a proof, which lifts it.  Padding after the call
  // is where a compiler that knew the callee never returns left its trace;
  // a call followed by more code still deserves the proof when the callee
  // holds nothing that returns.
  return NoReturnCallees &&
         CurrentImg->hasExecutableCodeOwnerAt(Target, ExecutableCodeOwners) &&
         (callIsFollowedByPadding(Rec) ||
          NoReturnCallees->mayNeverReturn(Target)) &&
         NoReturnCallees->neverReturns(Target, NoReturnCalleeDepth);
}

bool CFGBuilder::callIsFollowedByPadding(const InsnRecord &Rec) const {
  const va_t Next = Rec.Addr + Rec.Size;
  if (isKnownFunctionEntry(Next))
    return true;
  const Arch A = CurrentImg->Arch;
  const Segment *Seg = CurrentImg->getSegmentFor(Next);
  if (!Seg || Next < Seg->VA || Next - Seg->VA >= Seg->Data.size())
    return false;
  const uint8_t *Bytes = Seg->Data.data() + (Next - Seg->VA);
  const size_t Available = Seg->Data.size() - (Next - Seg->VA);
  const size_t Window =
      std::min<size_t>(Available, limits::kMaxAlignmentPaddingBytes + 1);
  // GCC and Clang align the next function with no-ops where MSVC pads with
  // traps.  The same no-ops before a label of this function are reached by
  // falling through, so only a run that ends at a trap, at another function's
  // entry or at the end of the code counts.
  size_t Skipped = 0;
  while (Skipped < Window && !isTrapPaddingByte(A, Bytes[Skipped])) {
    const auto Mode = CurrentImg->instructionModeAt(Next + Skipped, Rec.Mode);
    if (!Mode)
      break;
    const size_t Length =
        alignmentNopLength(A, Bytes + Skipped, Window - Skipped, *Mode);
    if (Length == 0)
      break;
    Skipped += Length;
  }
  if (Skipped > limits::kMaxAlignmentPaddingBytes)
    return false;
  if (Skipped != 0 && Skipped == Available)
    return true;
  return isTrapPaddingByte(A, Bytes[Skipped]) ||
         (Skipped != 0 && isKnownFunctionEntry(Next + Skipped));
}

bool CFGBuilder::codeRangeEndsAt(va_t Address, va_t Next) const {
  // Another fragment of this function may continue right where one ends.
  if (isCurrentOwnedFragment(Next))
    return false;
  // A primary may list a cold fragment without a separate unwind record for
  // that fragment. Its end is still an ownership boundary.
  if (isCurrentOwnedFragment(Address) && Next > Address &&
      isCurrentOwnedFragment(Next - 1) && !isCurrentOwnedCode(Next))
    return true;
  if (const ExceptionFunction *Owner =
          CurrentImg->ExceptionMetadata.findFunction(Address);
      Owner && exceptionEncodingBoundsOneFunction(Owner->Encoding) &&
      Owner->CodeRange.End == Next)
    return true;
  return CurrentImg->getFunctionMetadataEnd(CurrentFuncEntry,
                                            ExecutableCodeOwners) == Next;
}

void CFGBuilder::restoreAdjacentNoReturnCall(InsnRecord &Rec,
                                             va_t DecodedCallTarget) {
  if (!CurrentImg ||
      (CurrentImg->Arch != Arch::X86 && CurrentImg->Arch != Arch::X64) ||
      DecodedCallTarget == InvalidVA ||
      DecodedCallTarget != Rec.Addr + Rec.Size || Rec.Ops.size() != 2)
    return;
  const auto &TRI = getTargetRegInfo(CurrentImg->Arch);
  const auto Stack = NdVar::reg(TRI.StackPointer, TRI.PointerSize);
  const auto &Adjust = Rec.Ops[0];
  const auto &Push = Rec.Ops[1];
  if (Adjust.Opcode != NdOp::INT_SUB || Adjust.NumInputs != 2 ||
      Adjust.Output != Stack || Adjust.Inputs[0] != Stack ||
      !Adjust.Inputs[1].isConst() ||
      Adjust.Inputs[1].Offset != TRI.PointerSize ||
      Push.Opcode != NdOp::STORE || Push.NumInputs != 2 ||
      Push.Inputs[0] != Stack || !Push.Inputs[1].isConst() ||
      Push.Inputs[1].Size != TRI.PointerSize ||
      Push.Inputs[1].Offset != DecodedCallTarget)
    return;
  InsnRecord Candidate = Rec;
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = Rec.Addr;
  Call.Seq = Adjust.Seq;
  Call.Output = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
  Call.addInput(Push.Inputs[1]);
  Candidate.Ops = {Call};
  // The established no-return target index owns this decision. Ordinary
  // call-next/POP sequences keep their physical push and architectural PC.
  if (isNoReturnCall(Candidate))
    Rec.Ops = std::move(Candidate.Ops);
}

// SPU branches can write a link outside the ABI link register and
// change interrupt state. Synthetic fallthrough stubs have no such prefix.
static bool hasSPUTailPrefix(Arch A, llvm::ArrayRef<LowOp> Ops) {
  return A == Arch::SPU && Ops.size() > 1 &&
         (Ops.back().Opcode == NdOp::BRANCH ||
          Ops.back().Opcode == NdOp::INDIR_BR);
}

void CFGBuilder::rewriteAsTailCall(InsnRecord &Rec) {
  if (!CurrentImg)
    return;
  va_t Target = Rec.BranchTarget;

  // For a transfer with no other effects, drop every op it
  // lifted to (e.g. x86 emits a lone BRANCH; ARM also emits a `COPY PC, target`
  // pipeline model whose leftover constant would otherwise pollute
  // call-argument recovery) and replace them with CALL(retReg, target) +
  // RETURN(retReg), mirroring a real `call target; ret`.  Downstream ABI
  // recovery then recovers the call arguments set up before the branch.
  auto Transfer = directTailCallOperations(CurrentImg->Arch, Rec.Addr, Target);
  // A tail call into the routine a checked cookie check reports a mismatch
  // through ends its path at the call, as a direct call of it does: that
  // routine never returns (BinaryImage's SecurityFailureVAs), so nothing
  // returns through the tail call.  It stays a tail call, whose callee finds
  // its arguments where its caller was entered with them.  Other tail calls
  // into routines that never return keep the return they stand for, which
  // return-contract inference still reads.
  const auto &Failures = CurrentImg->DynInfo.SecurityFailureVAs;
  const bool NeverReturns =
      std::binary_search(Failures.begin(), Failures.end(), Target);
  if (NeverReturns)
    Transfer.pop_back();
  if (Rec.DelaySlot || hasSPUTailPrefix(CurrentImg->Arch, Rec.Ops)) {
    // Only replace the final transfer. Physical-member slices stay stable.
    const int Sequence = Rec.Ops.back().Seq;
    Rec.Ops.pop_back();
    for (size_t I = 0; I < Transfer.size(); ++I) {
      Transfer[I].Seq = Sequence + I;
      Rec.Ops.push_back(std::move(Transfer[I]));
    }
  } else {
    Rec.Ops = std::move(Transfer);
  }

  Rec.IsBranch = false;
  Rec.IsCond = false;
  Rec.IsIndirect = false;
  Rec.IsCall = true;
  Rec.IsRet = true;
  Rec.IsNoReturnCall = NeverReturns;
  // Synthetic fallthrough stubs have no decoded immediate to preserve.
  Rec.Immediate = Target;
  Rec.BranchTarget = InvalidVA;
  CallTargets.insert(CurrentImg->ppc64GlobalEntry(Target));
}

void CFGBuilder::rewriteGoInlinedRoutineCall(const BinaryImage &Img,
                                             InsnRecord &Rec, va_t Next) {
  const va_t Target = *Rec.Immediate;
  if (!goInlinedRoutineAt(Img, Target))
    return;
  if (GoInlinedRoutineBodiesImage != &Img) {
    GoInlinedRoutineBodies.clear();
    GoInlinedRoutineBodiesImage = &Img;
  }
  auto Found = GoInlinedRoutineBodies.find(Target);
  if (Found == GoInlinedRoutineBodies.end())
    Found = GoInlinedRoutineBodies
                .emplace(Target, goInlinedRoutineBody(Img, Target))
                .first;
  if (!Found->second)
    return;
  std::vector<LowOp> Ops;
  // arm64's BL leaves the return address in the link register, which the
  // body's RET reads; x86's CALL pushes what its RET pops, which stays out.
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  if (!TRI.CallPushesReturnAddress && TRI.LinkRegister) {
    LowOp Link;
    Link.Opcode = NdOp::COPY;
    Link.Output = NdVar::reg(TRI.LinkRegister, TRI.PointerSize);
    Link.addInput(NdVar::cst(Next, TRI.PointerSize));
    Ops.push_back(Link);
  }
  Ops.insert(Ops.end(), Found->second->begin(), Found->second->end());
  for (size_t I = 0; I < Ops.size(); ++I) {
    Ops[I].Addr = Rec.Addr;
    Ops[I].Seq = static_cast<int>(I);
  }
  Rec.Ops = std::move(Ops);
  Rec.IsCall = false;
  Rec.Immediate.reset();
  CallTargets.erase(Target);
}

void CFGBuilder::setMachineOutlinedRoutines(
    const BinaryImage &Img, std::vector<std::pair<va_t, uint64_t>> Routines) {
  MachineOutlinedRoutines = std::move(Routines);
  MachineOutlinedBodies.clear();
  MachineOutlinedRoutinesImage = &Img;
  MachineOutlinedRoutinesData = Img.Symbols.data();
  MachineOutlinedRoutinesCount = Img.Symbols.size();
}

void CFGBuilder::rewriteMachineOutlinedCall(const BinaryImage &Img,
                                            InsnRecord &Rec, va_t Next) {
  if (Img.Arch != Arch::AArch64)
    return;
  if (MachineOutlinedRoutinesImage != &Img ||
      MachineOutlinedRoutinesData != Img.Symbols.data() ||
      MachineOutlinedRoutinesCount != Img.Symbols.size())
    setMachineOutlinedRoutines(Img, machineOutlinedRoutineEntries(Img));
  const va_t Target = *Rec.Immediate;
  const auto Routine = llvm::lower_bound(MachineOutlinedRoutines,
                                         std::make_pair(Target, uint64_t{0}));
  if (Routine == MachineOutlinedRoutines.end() || Routine->first != Target)
    return;
  // Two symbols that name one routine must agree on its size.
  const uint64_t Size =
      std::next(Routine) != MachineOutlinedRoutines.end() &&
              std::next(Routine)->first == Target
          ? std::max(Routine->second, std::next(Routine)->second)
          : Routine->second;
  auto Found = MachineOutlinedBodies.find(Target);
  if (Found == MachineOutlinedBodies.end())
    Found = MachineOutlinedBodies
                .emplace(Target,
                         machineOutlinedRoutineBody(
                             Img, Target, Size,
                             [&](va_t Address) {
                               return isKnownFunctionEntry(Address) ||
                                      hasFunctionSymbolAtIndexed(Img, Address);
                             }))
                .first;
  if (!Found->second)
    return;
  const MachineOutlinedBody &Body = *Found->second;
  const auto Call = llvm::find_if(
      Rec.Ops, [](const LowOp &Op) { return Op.Opcode == NdOp::CALL; });
  if (Call == Rec.Ops.end())
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  std::vector<LowOp> Ops;
  // BL leaves the return address in the link register, where the routine's
  // RET, or the call it moved in, returns through.
  LowOp Link;
  Link.Opcode = NdOp::COPY;
  Link.Output = NdVar::reg(TRI.LinkRegister, TRI.PointerSize);
  Link.addInput(NdVar::cst(Next, TRI.PointerSize));
  Ops.push_back(Link);
  Ops.insert(Ops.end(), Body.Ops.begin(), Body.Ops.end());
  switch (Body.Exit) {
  case MachineOutlinedBody::ExitKind::Return:
    break;
  case MachineOutlinedBody::ExitKind::Call: {
    LowOp Moved = *Call;
    Moved.Inputs[0] = NdVar::cst(Body.CallTarget, Moved.Inputs[0].Size);
    Ops.push_back(Moved);
    break;
  }
  case MachineOutlinedBody::ExitKind::IndirectCall: {
    LowOp Moved;
    Moved.Opcode = NdOp::INDIR_CALL;
    Moved.Output = Call->Output;
    Moved.addInput(Body.CallThrough);
    Ops.push_back(Moved);
    break;
  }
  }
  for (size_t I = 0; I < Ops.size(); ++I) {
    Ops[I].Addr = Rec.Addr;
    Ops[I].Seq = static_cast<int>(I);
  }
  Rec.Ops = std::move(Ops);
  Rec.IsCall = Rec.IsIndirect = Rec.IsBranch = Rec.IsCond = Rec.IsRet = false;
  Rec.BranchTarget = InvalidVA;
  Rec.Immediate.reset();
  CallTargets.erase(Target);
  classifyInsn(Rec);
}

void CFGBuilder::rewriteOwnInteriorCall(const BinaryImage &Img, InsnRecord &Rec,
                                        va_t Next) {
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  if (!TRI.CallPushesReturnAddress)
    return;
  // A call to an internal label can either return normally or abandon the
  // invocation. Its pushed return address is a value like any other.
  // Whether a return later pops it is for
  // classifyOwnInteriorCalls to prove.  A body is the extent an unwind record
  // declares (a function-table entry or a DWARF FDE); a range recovered from
  // code or shared by several functions bounds nothing.  The function must own
  // the record that starts at its entry. A call inside that record is interior
  // to it; a call this function reaches inside another record's body, after
  // a jump into code that record owns, is interior to that record instead.
  const va_t Target = *Rec.Immediate;
  const ExceptionFunction *Self =
      Img.ExceptionMetadata.findFunction(CurrentFuncEntry);
  const ExceptionFunction *Own = Img.ExceptionMetadata.findFunction(Rec.Addr);
  const bool Interior = Self && Self->Kind == RuntimeFunctionKind::Primary &&
                        Self->CodeRange.Begin == CurrentFuncEntry && Own &&
                        Own->Kind == RuntimeFunctionKind::Primary &&
                        exceptionEncodingBoundsOneFunction(Own->Encoding) &&
                        Own->CodeRange.contains(Rec.Addr) &&
                        Own->CodeRange.contains(Target) &&
                        Target != Own->CodeRange.Begin;
  if (!Interior && !(Rec.Size == 5 && Target > Next &&
                     x86LinuxRetpolineRegister(Img, Rec.Addr, Target)))
    return;
  if (isKnownFunctionEntry(Target) || KeptOwnInteriorCallTargets.count(Target))
    return;
  const uint16_t PtrSize = TRI.PointerSize;
  const NdVar Sp = NdVar::reg(TRI.StackPointer, PtrSize);
  LowOp Sub;
  Sub.Opcode = NdOp::INT_SUB;
  Sub.Output = Sp;
  Sub.addInput(Sp);
  Sub.addInput(NdVar::scalar(PtrSize, PtrSize));
  Sub.Addr = Rec.Addr;
  Sub.Seq = 0;
  LowOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(Sp);
  Store.addInput(NdVar::cst(Next, PtrSize));
  Store.Addr = Rec.Addr;
  Store.Seq = 1;
  LowOp Jump;
  Jump.Opcode = NdOp::BRANCH;
  Jump.addInput(NdVar::cst(Target, PtrSize));
  Jump.Addr = Rec.Addr;
  Jump.Seq = 2;
  Rec.Ops = {Sub, Store, Jump};
  Rec.IsCall = false;
  Rec.IsBranch = true;
  Rec.BranchTarget = Target;
  CallTargets.erase(Target);
  OwnInteriorCallSites[Target].insert(Rec.Addr);
}

void CFGBuilder::rewriteOwnInteriorReturn(const BinaryImage &Img,
                                          InsnRecord &Rec) {
  const auto It = OwnInteriorReturns.find(Rec.Addr);
  if (It == OwnInteriorReturns.end())
    return;
  const auto *Segment = Img.getSegmentFor(Rec.Addr);
  // Only a decoded, bare near RET is admitted. Far returns and immediate
  // cleanup need different contracts; a stale plan must never replace them.
  if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64) || !Segment ||
      Rec.Addr < Segment->VA ||
      Rec.Addr - Segment->VA >= Segment->Data.size() ||
      Segment->Data[Rec.Addr - Segment->VA] != 0xc3 || Rec.Size != 1 ||
      !Rec.IsRet || Rec.IsCall || Rec.IsCond || Rec.Ops.size() != 1 ||
      Rec.Ops.front().Opcode != NdOp::RETURN) {
    UnsupportedInstructionAddresses.insert(Rec.Addr);
    return;
  }
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const auto SP = NdVar::reg(TRI.StackPointer, TRI.PointerSize);
  LowOp Pop;
  Pop.Opcode = NdOp::INT_ADD;
  Pop.Output = SP;
  Pop.addInput(SP);
  Pop.addInput(NdVar::scalar(TRI.PointerSize, TRI.PointerSize));
  Pop.Addr = Rec.Addr;
  Pop.Seq = 0;
  LowOp Resume;
  Resume.Opcode = NdOp::BRANCH;
  Resume.addInput(NdVar::cst(It->second.Continuation, TRI.PointerSize));
  Resume.Addr = Rec.Addr;
  Resume.Seq = 1;
  Rec.Ops = {Pop, Resume};
  Rec.IsRet = Rec.IsIndirect = false;
  Rec.IsBranch = true;
  Rec.BranchTarget = It->second.Continuation;
  Rec.Immediate = It->second.Continuation;
}

void CFGBuilder::rewriteOwnInteriorTailReturn(const BinaryImage &Img,
                                              InsnRecord &Rec) {
  // A tail jump to a plain RET pops this very slot. Normalize it before
  // ordinary tail-call conversion, on both passes of the slot proof.
  const unsigned StoreSize = Img.Arch == Arch::X64 ? 4 : 3;
  const bool ViaThunk =
      Rec.IsBranch && !Rec.IsIndirect && !Rec.IsCond && Rec.Ops.size() == 1 &&
      Rec.Ops.front().Opcode == NdOp::BRANCH &&
      ((Img.X86LinuxSites && Img.X86LinuxSites->isReturnThunkJump(
                                 Img, Rec.Addr, Rec.Size, Rec.BranchTarget)) ||
       (Rec.Size == 5 && !OwnInteriorCallSites.empty() &&
        Rec.Addr >= StoreSize &&
        OwnInteriorCallSites.count(Rec.Addr - StoreSize) &&
        isX86LinuxPlainReturn(Img, Rec.Addr)));
  if (ViaThunk) {
    const auto &TRI = getTargetRegInfo(Img.Arch);
    auto &Ret = Rec.Ops.front();
    Ret.Opcode = NdOp::RETURN;
    Ret.Inputs[0] = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
    Rec.IsBranch = false;
    Rec.IsRet = true;
    Rec.BranchTarget = InvalidVA;
    Rec.Immediate.reset();
  }
  if (!OwnInteriorTailReturns.count(Rec.Addr))
    return;
  const auto *Segment = Img.getSegmentFor(Rec.Addr);
  if ((Img.Arch != Arch::X64 && Img.Arch != Arch::X86) ||
      (!ViaThunk &&
       (!Segment || Rec.Addr < Segment->VA ||
        Rec.Addr - Segment->VA >= Segment->Data.size() ||
        Segment->Data[Rec.Addr - Segment->VA] != 0xc3 || Rec.Size != 1)) ||
      !Rec.IsRet || Rec.IsCall || Rec.IsCond || Rec.Ops.size() != 1 ||
      Rec.Ops.front().Opcode != NdOp::RETURN) {
    UnsupportedInstructionAddresses.insert(Rec.Addr);
    return;
  }
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const NdVar SP = NdVar::reg(TRI.StackPointer, TRI.PointerSize);
  // A decoded RET has no other temporary. LowToMed keeps its instruction
  // identity distinct from temporaries used by the preceding STORE.
  const NdVar Target = NdVar::tmp(0, TRI.PointerSize);
  LowOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Output = Target;
  Load.addInput(SP);
  LowOp Pop;
  Pop.Opcode = NdOp::INT_ADD;
  Pop.Output = SP;
  Pop.addInput(SP);
  Pop.addInput(NdVar::scalar(TRI.PointerSize, TRI.PointerSize));
  LowOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.Output = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
  Call.addInput(Target);
  LowOp Return = Rec.Ops.front();
  Rec.Ops = {Load, Pop, Call, Return};
  for (size_t I = 0; I < Rec.Ops.size(); ++I) {
    Rec.Ops[I].Addr = Rec.Addr;
    Rec.Ops[I].Seq = I;
  }
  Rec.IsCall = Rec.IsRet = Rec.IsIndirect = true;
  Rec.IsBranch = Rec.IsCond = false;
  Rec.BranchTarget = InvalidVA;
  Rec.Immediate.reset();
}

void CFGBuilder::rewriteAsIndirectTailCall(InsnRecord &Rec) {
  if (!CurrentImg)
    return;

  // Capture the indirect branch target (the function-pointer register/temp)
  // and its instruction-local definition slice before replacing the control
  // transfer.  x86 memory-indirect JMP materializes the effective address and
  // LOAD in the same instruction, and LiftState temporary ids are reused by
  // every later instruction.  Keeping only the naked temp after clearing the
  // record therefore reconnects the tail call to an unrelated later temp once
  // SSA is built (often a one-byte flag calculation).
  NdVar Target;
  size_t BranchIndex = Rec.Ops.size();
  for (size_t I = 0; I < Rec.Ops.size(); ++I)
    if (Rec.Ops[I].Opcode == NdOp::INDIR_BR && Rec.Ops[I].NumInputs >= 1) {
      Target = Rec.Ops[I].Inputs[0];
      BranchIndex = I;
      break;
    }
  if (BranchIndex == Rec.Ops.size())
    return;

  auto sameStorage = [](const NdVar &Left, const NdVar &Right) {
    return Left.Space == Right.Space && Left.Offset == Right.Offset &&
           Left.Size == Right.Size;
  };
  std::vector<NdVar> Needed{Target};
  std::vector<bool> Keep(BranchIndex, false);
  for (size_t I = BranchIndex; I-- > 0;) {
    const LowOp &Candidate = Rec.Ops[I];
    if (Candidate.Output.Size == 0)
      continue;
    const bool DefinesNeeded =
        std::any_of(Needed.begin(), Needed.end(), [&](const NdVar &Value) {
          return sameStorage(Candidate.Output, Value);
        });
    if (!DefinesNeeded)
      continue;
    Keep[I] = true;
    for (uint8_t Input = 0; Input < Candidate.NumInputs; ++Input)
      if (!Candidate.Inputs[Input].isConst())
        Needed.push_back(Candidate.Inputs[Input]);
  }

  const auto &TRI = getTargetRegInfo(CurrentImg->Arch);
  NdVar RetReg = NdVar::reg(TRI.IntReturnReg, TRI.integerReturnWordBytes());
  va_t At = Rec.Addr;

  // Replace `bx reg` (+ any unrelated ARM `COPY PC, next` pipeline model) with
  // an indirect call followed by a return.  Retain only the backward slice
  // that computes an instruction-local target, so a memory-indirect x86 tail
  // call keeps its address arithmetic and LOAD without leaking unrelated
  // architectural bookkeeping into call-argument recovery.
  std::vector<LowOp> Rewritten;
  Rewritten.reserve(BranchIndex + 2);
  const bool Preserve =
      Rec.DelaySlot || hasSPUTailPrefix(CurrentImg->Arch, Rec.Ops);
  for (size_t I = 0; I < BranchIndex; ++I)
    if (Preserve || Keep[I])
      Rewritten.push_back(Rec.Ops[I]);

  LowOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.Output = RetReg;
  Call.addInput(Target);
  Call.Addr = At;
  Call.Seq = Rec.Ops[BranchIndex].Seq;
  Rewritten.push_back(Call);

  LowOp Ret;
  Ret.Opcode = NdOp::RETURN;
  Ret.addInput(RetReg);
  Ret.Addr = At;
  Ret.Seq = Call.Seq + 1;
  Rewritten.push_back(Ret);
  Rec.Ops = std::move(Rewritten);

  Rec.IsBranch = false;
  Rec.IsCond = false;
  Rec.IsIndirect = true;
  Rec.IsCall = true;
  Rec.IsRet = true;
  Rec.BranchTarget = InvalidVA;
  // A jump through the slot of an import that never returns, as a PLT entry
  // of exit, never returns either, as a call through that slot does not.
  // A loader binding or immutable code pointer proves the target. A jump
  // that ends its function's code range is an ordinary tail call.
  Rec.IsNoReturnCall =
      Target.isConst() &&
      libc::isNoReturnLoadedTarget(*CurrentImg, Target.Offset, NoReturnTargets);
}

} // namespace neverd
