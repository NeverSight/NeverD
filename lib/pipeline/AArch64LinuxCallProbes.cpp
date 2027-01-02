//===- AArch64LinuxCallProbes.cpp - Kernel call evidence -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxCallProbes.h"

#include "PipelineCallAbiDetail.h"

#include "neverd/decode/AArch64/AArch64FastClassify.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/types/BTFTypeImport.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <iterator>
#include <string>
#include <utility>

namespace neverd::pipeline_detail {

bool canProbeKernelCall(const BinaryImage &Image, va_t At, va_t Target) {
  const auto &Kernel = *Image.AArch64LinuxKernel;
  if (Kernel.isReplacementStorage(Target) || Image.functionHasBytePatch(Target))
    return false;
  // LowIR keeps the physical address for a selected replacement, but
  // the decoded call runs at the patch site. Only a current external
  // transfer can witness the target. Never decode stored words as code.
  if (Kernel.isReplacementStorage(At)) {
    for (const auto &Edge : Kernel.ReplacementTransfers) {
      if (!Edge.IsCall || Edge.Target != Target)
        continue;
      const auto Alts = aarch64LinuxAlternativesFrom(Image, Edge.Site);
      if (Alts.empty() || Alts.front().Site != Edge.Site)
        continue;
      const auto &Alt = Alts.front();
      if (At - Alt.Replacement == Edge.Instruction - Alt.Site &&
          Target != Alt.continuation() &&
          aarch64LinuxAlternativeIsCurrent(Image, Alt))
        return true;
    }
    return false;
  }
  if (Image.DataInCode.contains(At) || Image.hasBytePatchIn(At, 4) ||
      !Image.hasExecutableCodeOwnerRange(At, 4))
    return false;
  const auto *Bytes = Image.readVA(At, 4);
  return Bytes &&
         a64fast::directCallTarget(readLE<uint32_t>(Bytes), At) == Target;
}

std::optional<AArch64LinuxRoutineABI>
kernelInputVariant(const LocalRegisterEffect &Effect,
                   AArch64LinuxRoutineABI ABI,
                   llvm::ArrayRef<va_t> NullaryTargets) {
  using Kind = AArch64LinuxRoutineABI;
  if (Effect.Incomplete || Effect.UnknownEntryReads ||
      Effect.UnknownObservers || Effect.Blocks.empty())
    return std::nullopt;
  // Backports can change both arity and register position within a single
  // release. Count only explicit reads before a definition or a call. In
  // particular a guard may precede the first use of the per-CPU pointer.
  // Propagate each of X0..X2 at most once per block, including retry edges.
  llvm::SmallVector<unsigned, 16> Seen(Effect.Blocks.size(), 0);
  llvm::SmallVector<std::pair<size_t, unsigned>, 8> Work;
  Work.emplace_back(0, 7);
  uint8_t Width[3]{};
  bool ForwardsFlag = false;
  while (!Work.empty()) {
    auto [Index, Live] = Work.pop_back_val();
    Live &= ~Seen[Index];
    if (!Live)
      continue;
    Seen[Index] |= Live;
    const auto &Block = Effect.Blocks[Index];
    for (const auto &Step : Block.Steps) {
      // Unknown calls conservatively observe whole register families.
      // Their synthetic reads do not tell us the incoming C widths.
      if (Step.Callee != InvalidVA || Step.UnknownCall ||
          Step.UnknownTailCall || Step.FixedArguments || Step.TailCallee ||
          Step.FixedTailCall) {
        // Do not infer that an outlined trace dropped the invalid flag
        // if the entry value of W1 can still reach a call.
        // A reset path can call the firmware cleanup with X1 still
        // live. Its proven void(void) contract cannot observe X1.
        if ((Live & 2) && !ForwardsFlag)
          ForwardsFlag = Step.Callee == InvalidVA ||
                         !llvm::binary_search(NullaryTargets, Step.Callee);
        Live = 0;
        break;
      }
      for (unsigned I = 0; I < 3; ++I)
        if (Live & (1u << I)) {
          Width[I] = std::max(Width[I], Step.Reads[I]);
          if (Step.LowWrites[I])
            Live &= ~(1u << I);
        }
      Live &= ~Step.Kills;
      if (!Live || Step.Exits) {
        Live = 0;
        break;
      }
    }
    if (Live)
      for (size_t Next : Block.Succs)
        if (Live & ~Seen[Next])
          Work.emplace_back(Next, Live);
  }
  if (ABI == Kind::KVMPSCIRelay || ABI == Kind::KVMModuleLoad) {
    // The relay gained a u32 function ID. The module loader dropped a
    // token output pointer. Neither change is tied to a GKI release.
    if (Width[0] == 8 && !Width[2]) {
      if (!Width[1] && !ForwardsFlag)
        return ABI;
      if (ABI == Kind::KVMPSCIRelay && Width[1] == 4)
        return Kind::KVMPSCIRelayID;
      if (ABI == Kind::KVMModuleLoad && Width[1] == 8)
        return Kind::KVMModuleLoadToken;
    }
  } else if (ABI == Kind::KVMTraceHostHCall) {
    if (Width[0] == 4 && !Width[2]) {
      if (!Width[1] && !ForwardsFlag)
        return Kind::KVMTraceHostHCallID;
      if (Width[1] == 4 || Width[1] == 1)
        return ABI;
    }
  } else if (ABI == Kind::ArmPMUFreeIRQ) {
    if (Width[0] == 8 && Width[1] == 4 && Width[2] == 4)
      return Kind::ArmPMUFreeIRQWithBank;
    if (Width[0] == 4 && Width[1] == 4 && !Width[2])
      return ABI;
  } else if (!Width[1] && !Width[2] &&
             (((ABI == Kind::OptionalCPU || ABI == Kind::WakeIRQInsert) &&
               Width[0] == 4) ||
              ((ABI == Kind::KernelNEON || ABI == Kind::OptionalTracePointer) &&
               Width[0] == 8))) {
    return ABI;
  }
  return std::nullopt;
}

static bool hasJumpLabel(const AArch64LinuxKernelMetadata &Kernel, va_t Begin,
                         va_t End) {
  const auto It =
      llvm::lower_bound(Kernel.JumpLabels, Begin,
                        [](const auto &K, va_t PC) { return K.Site < PC; });
  return It != Kernel.JumpLabels.end() && It->Site < End;
}

// Context tracking can inline a per-CPU offset read. The VHE patch
// substitutes TPIDR_EL2 for TPIDR_EL1 but must write the same register.
static bool preservesTrackingInputs(const BinaryImage &Image, va_t Entry,
                                    va_t End) {
  const auto &Kernel = *Image.AArch64LinuxKernel;
  if (hasJumpLabel(Kernel, Entry, End) ||
      !Kernel.exceptionSitesIn(Entry, End).empty())
    return false;
  return !Kernel.mayPatchInstructions(Image, Entry, End) ||
         Kernel.onlyPerCPUOffsetPatches(Image, Entry, End);
}

// The static helpers take (bool user, int offset) in C, even in BTF
// after specialization. A path that returns with unchanged X0 does not
// consume it. Only infer void(void) if neither incoming word is observed.
bool specializedContextTransition(
    const BinaryImage &Image, const LowFunc &Body,
    const std::map<va_t, GPRFamilyMask> &StateInputs) {
  if (Body.AnalysisOnly ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Body)) ||
      !preservesTrackingInputs(Image, Body.Entry,
                               Body.Entry + Body.computedSize()))
    return false;
  // Some builds outline the per-CPU read. Only MRS X0,TPIDR_EL1; RET
  // (including its same-register VHE replacement) establishes that a
  // subsequent X0 read cannot observe the incoming bool. A zero-argument
  // declaration by itself does not prove this.
  LocalRegisterEffect Offset;
  LocalRegisterEffectRefs Leaves;
  for (const auto &Block : Body.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
        continue;
      const va_t Target = Op.Inputs[0].Offset;
      if (Leaves.contains(Target))
        continue;
      const auto *Bytes = Image.readVA(Target, 8);
      if (!Bytes || readLE<uint32_t>(Bytes) != 0xd538d080 ||
          readLE<uint32_t>(Bytes + 4) != 0xd65f03c0 ||
          !Image.isCodeAddress(Target) || !Image.isCodeAddress(Target + 4) ||
          Image.hasBytePatchIn(Target, 8) ||
          !preservesTrackingInputs(Image, Target, Target + 8))
        continue;
      if (Offset.Blocks.empty())
        Offset.Blocks.emplace_back().Steps.emplace_back().Kills = 1;
      Leaves.emplace(Target, &Offset);
    }
  const auto Unread =
      unreadAArch64VoidArguments(Image, Body, &StateInputs, std::move(Leaves));
  return (Unread & 3) == 3;
}

// The source probe returns void. In a specialized copy the bitmap is a
// global, but W0 is still read after writing ZCR_EL1 and calling sve_get_vl.
// A nullary declaration alone does not prove that the getter overwrites X0.
bool specializedSVEProbe(const BinaryImage &Image, const PipelineResult &Result,
                         const LowFunc &Body,
                         const std::map<va_t, const LowFunc *> &Selected) {
  if (Body.AnalysisOnly || !lowBlocksShowEveryEntry(CallRegisterBodyView(Body)))
    return false;
  const auto &Kernel = *Image.AArch64LinuxKernel;
  va_t Getter = InvalidVA;
  for (const auto &Block : Body.Blocks) {
    bool WritesZCR = false;
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 3 &&
          Op.Inputs[0] == NdVar::cst(unsigned(Intrinsic::Msr), 2) &&
          Op.Inputs[1] == NdVar::scalar(AARCH64_SYSREG_ZCR_EL1, 2))
        WritesZCR = true;
      if (Op.Opcode != NdOp::CALL || !WritesZCR)
        continue;
      if (!Op.NumInputs || !Op.Inputs[0].isConst() || Op.Addr < Body.Entry ||
          Kernel.mayPatchInstructions(Image, Body.Entry, Op.Addr + 4) ||
          hasJumpLabel(Kernel, Body.Entry, Op.Addr + 4))
        return false;
      const va_t Target = Op.Inputs[0].Offset;
      if ((Getter != InvalidVA && Getter != Target) ||
          Image.statedFunctionNameAt(Target) != "sve_get_vl")
        return false;
      Getter = Target;
      WritesZCR = false;
    }
  }
  if (Getter == InvalidVA)
    return false;
  bool Specialized = false;
  const auto Check = [&](const LowFunc &Read) {
    const auto End = Read.Entry + Read.computedSize();
    if (Read.AnalysisOnly || !Read.hasCompleteLiftCoverage() ||
        !lowBlocksShowEveryEntry(CallRegisterBodyView(Read)) ||
        Kernel.mayPatchInstructions(Image, Read.Entry, End) ||
        hasJumpLabel(Kernel, Read.Entry, End) ||
        !Kernel.exceptionSitesIn(Read.Entry, End).empty())
      return;
    const auto Effect = localRegisterEffect(Image, Read);
    const auto Unread = unreadAArch64VoidArguments(Image, Body, nullptr,
                                                   {{Read.Entry, &Effect}});
    Specialized = Unread & 1;
  };
  if (const auto It = Selected.find(Getter); It != Selected.end())
    Check(*It->second);
  else
    visitOmittedCallSignatureBodies(Image, Result, {Getter}, Check);
  return Specialized;
}

// set_p*_at(mm, addr, slot, value) can be outlined after eliminating
// mm and addr. A name or the number of writes before BL does not tell
// us whether this happened. In particular the MTE path can itself call a
// helper before any write to X2-X7.
std::optional<SourceFunctionTypeHint>
pageTableInstallSignature(const BinaryImage &Image, const LowFunc &Body,
                          const std::map<va_t, GPRFamilyMask> &CallInputs) {
  if (Body.AnalysisOnly || Body.Blocks.empty() ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Body)) ||
      !Body.UnprovenReturnAddresses.empty() ||
      Image.functionHasBytePatch(Body.Entry))
    return std::nullopt;
  const auto Unread = unreadAArch64VoidArguments(Image, Body, &CallInputs);
  if (Unread != 0xfc && Unread != 0xf0)
    return std::nullopt;

  // An opaque call can keep an argument live without the setter itself
  // ever observing it. Require both incoming words before the first call.
  const bool Full = Unread == 0xf0;
  const auto Slot = NdVar::reg(Full ? a64reg::X2 : a64reg::X0, 8);
  const auto Value = NdVar::reg(Full ? a64reg::X3 : a64reg::X1, 8);
  bool SawSlot = false, SawValue = false;
  for (const auto &Op : Body.Blocks.front().Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      SawSlot |= Op.Inputs[I] == Slot;
      SawValue |= Op.Inputs[I] == Value;
    }
    if (SawSlot && SawValue)
      break;
    if (Op.Output.isReg() && ((!SawSlot && Op.Output.Offset == Slot.Offset) ||
                              (!SawValue && Op.Output.Offset == Value.Offset)))
      return std::nullopt;
  }
  if (!SawSlot || !SawValue)
    return std::nullopt;

  SourceCallTypeHint Call;
  auto &Hint = Call.Signature;
  Hint.ReturnType = NdType::makeVoid();
  const auto Word = NdType::makeInt(8, false);
  if (Full)
    Hint.Parameters = {{"mm", NdType::makePtr()}, {"addr", Word}};
  Hint.Parameters.push_back({"slot", NdType::makePtr()});
  Hint.Parameters.push_back({"value", Word});
  std::string Error;
  if (!assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error))
    return std::nullopt;
  return std::move(Hint);
}

// AUTIASP authenticates LR only. Don't trace a result through a call
// or an intrinsic with other implicit effects.
static bool isResultBarrier(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC)
    return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
  return !(Op.NumInputs == 3 &&
           Op.Inputs[0] == NdVar::cst(unsigned(Intrinsic::Autia), 2) &&
           Op.Output == NdVar::reg(a64reg::X30, 8));
}

// A C int only establishes the low word. A full-width spill after the
// call also observes the upper word, even when a later load uses only Wn.
// Require the lifter's architectural W0 write on every actual return,
// within the return block itself; do not infer across an unknown edge.
bool returnsViaW0(const BinaryImage &Image, const LowFunc &Body,
                  unsigned ValueBytes) {
  if (Body.AnalysisOnly ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Body)) ||
      !Body.UnprovenReturnAddresses.empty())
    return false;
  const auto &Kernel = *Image.AArch64LinuxKernel;
  bool Returns = false;
  for (const auto &Block : Body.Blocks) {
    if (!Block.Succs.empty()) {
      if (!Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::RETURN)
        return false;
      continue;
    }
    if (Block.Ops.empty() || !Block.ExceptionalSuccs.empty())
      return false;
    const auto &Exit = Block.Ops.back();
    if (Exit.Opcode == NdOp::INTRINSIC && Exit.NumInputs &&
        Exit.Inputs[0] == NdVar::cst(unsigned(Intrinsic::Brk), 2) &&
        Kernel.isFatalBugAt(Exit.Addr, Image))
      continue;
    if (Exit.Opcode != NdOp::RETURN || Exit.NumInputs != 1 ||
        Exit.Inputs[0] != NdVar::reg(a64reg::X30, 8))
      return false;
    bool Word = false;
    auto Ops = llvm::ArrayRef(Block.Ops).drop_back();
    while (!Ops.empty()) {
      const auto &Op = Ops.back();
      Ops = Ops.drop_back();
      if (isResultBarrier(Op))
        return false;
      if (!Op.Output.isReg() || Op.Output.Offset != a64reg::X0)
        continue;
      if (Op.Opcode != NdOp::INT_ZEXT ||
          Op.Output != NdVar::reg(a64reg::X0, 8) ||
          Op.Inputs[0] != NdVar::reg(a64reg::X0, 4) ||
          Kernel.mayPatchInstructions(Image, Op.Addr, Block.EndAddr) ||
          hasJumpLabel(Kernel, Op.Addr, Block.EndAddr))
        return false;
      // A W0 write alone says nothing about bits 8..31 of a byte result.
      // Require the same instruction to establish the entire gap: a
      // fitting immediate or a zero extension from the result or less.
      if (ValueBytes < 4) {
        if (Ops.empty())
          return false;
        const auto &Move = Ops.back();
        if (Move.Addr != Op.Addr || Move.Output != Op.Inputs[0] ||
            Move.NumInputs != 1)
          return false;
        const auto &Source = Move.Inputs[0];
        const bool Fits = Move.Opcode == NdOp::COPY && Source.isConst() &&
                          Source.Size == 4 &&
                          Source.Offset < (1u << (8 * ValueBytes));
        const bool ZeroExtended = Move.Opcode == NdOp::INT_ZEXT &&
                                  Source.Size && Source.Size <= ValueBytes;
        if (!Fits && !ZeroExtended)
          return false;
      }
      Word = true;
      break;
    }
    if (!Word)
      return false;
    Returns = true;
  }
  return Returns;
}

static bool linkStackAuth(const LowOp &Op, Intrinsic ID) {
  const auto LR = NdVar::reg(a64reg::X30, 8);
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 3 &&
         Op.Inputs[0] == NdVar::cst(unsigned(ID), 2) && Op.Output == LR &&
         Op.Inputs[1] == LR && Op.Inputs[2] == NdVar::reg(a64reg::SP, 8);
}

// The private LR writer can disappear into its callers. A local name alone
// cannot establish that the indexed write and both arguments survived. Use
// the resolved selector and case labels, never the layout order of the arms.
bool writesVGICListRegister(const BinaryImage &Image, const LowFunc &Body) {
  constexpr unsigned Count =
      AARCH64_SYSREG_ICH_LR15_EL2 - AARCH64_SYSREG_ICH_LR0_EL2 + 1;
  const CallRegisterBodyView View(Body);
  if (Body.AnalysisOnly || !lowBlocksShowEveryEntry(View) ||
      Body.JumpTables.size() != 1 ||
      (Body.Blocks.size() != Count + 1 && Body.Blocks.size() != Count + 2))
    return false;
  const auto &Table = Body.JumpTables.front();
  if (!Table.IndexDomainAuthenticated || Table.AnalysisOnly ||
      Table.MutatedUnsafe || Table.Targets.size() != Count ||
      !Table.HasBaseAddr || Table.EntrySize != 4 || Table.EntryStride != 4 ||
      Image.hasBytePatchIn(Table.BaseAddr, Count * 4))
    return false;
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const va_t End = Body.Entry + Body.computedSize();
  const auto Storage =
      llvm::lower_bound(Kernel.ReplacementRanges, End,
                        [](const auto &R, va_t PC) { return R.first < PC; });
  if (Kernel.mayPatchInstructions(Image, Body.Entry, End) ||
      !Kernel.exceptionSitesIn(Body.Entry, End).empty() ||
      hasJumpLabel(Kernel, Body.Entry, End) ||
      (Storage != Kernel.ReplacementRanges.begin() &&
       std::prev(Storage)->second > Body.Entry))
    return false;

  // The entry may have a separate, already proven, range check. Require
  // a straight path to the one indexed load and no other argument reads.
  const auto Blocks = llvm::ArrayRef(Body.Blocks);
  const auto Prefix = Blocks.drop_back(Count);
  const auto &Dispatch = Prefix.back();
  if (Prefix.front().StartAddr != Body.Entry || !Prefix.front().Preds.empty() ||
      Dispatch.Ops.empty() || Dispatch.Ops.back().Addr != Table.InsnAddr ||
      Dispatch.Ops.back().Opcode != NdOp::INDIR_BR ||
      Dispatch.Succs.size() != Count ||
      (Prefix.size() == 2 && (Prefix.front().Succs.size() != 1 ||
                              Prefix.front().Succs.front() != Dispatch.Id)))
    return false;
  const auto LR = NdVar::reg(a64reg::X30, 8);
  NdVar Index{};
  bool Loaded = false;
  for (const auto &Block : Prefix) {
    if (!Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty())
      return false;
    for (const auto &Op : Block.Ops) {
      const auto Out = Op.Output;
      // A write to W0/W1 also replaces the incoming X0/X1.
      if (Out.isReg() && Out.Offset < a64reg::X8)
        return false;
      if (Op.Opcode == NdOp::INT_AND && !Index.Size && Out.isReg() &&
          Out.Size == 4 && Op.Inputs[0] == NdVar::reg(a64reg::X1, 4) &&
          Op.Inputs[1].isConst() && Op.Inputs[1].Offset == Count - 1) {
        Index = Out;
        continue;
      }
      if (Out.isReg() && Index.Size && Out.Offset == Index.Offset &&
          !(Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0] == Index))
        return false;
      for (unsigned I = 0; I != Op.NumInputs; ++I)
        if (Op.Inputs[I].isReg() && Op.Inputs[I].Offset < a64reg::X8)
          return false;
      if (Op.Opcode == NdOp::INTRINSIC &&
          !linkStackAuth(Op, Intrinsic::Pacia)) {
        if (Loaded || !Index.Size || !lowAArch64AddressLoadShapeIsValid(Op) ||
            Op.Inputs[kAddressMemoryIndexOperand + 1] !=
                NdVar::reg(Index.Offset, 8))
          return false;
        Loaded = true;
      } else if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
                 Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD)
        return false;
    }
  }
  unsigned Seen = 0;
  for (const auto &Arm : Blocks.take_back(Count)) {
    const auto It = llvm::find(Table.Targets, Arm.StartAddr);
    if (It == Table.Targets.end() || !Arm.Succs.empty() ||
        !Arm.ExceptionalSuccs.empty() || !Arm.ExceptionalPreds.empty())
      return false;
    const auto Slot = Table.caseLabel(It - Table.Targets.begin());
    if (Slot < 0 || Slot >= Count || (Seen & (1u << Slot)))
      return false;
    Seen |= 1u << Slot;
    auto Ops = llvm::ArrayRef(Arm.Ops);
    if (!Ops.empty() && Ops.front().Opcode == NdOp::NOP)
      Ops = Ops.drop_front(); // BTI J
    if (Ops.size() < 2 || Ops.size() > 3 ||
        (Ops.size() == 3 && !linkStackAuth(Ops[1], Intrinsic::Autia)) ||
        Ops.back().Opcode != NdOp::RETURN || Ops.back().Inputs[0] != LR)
      return false;
    const auto &Write = Ops.front();
    if (Write.Opcode != NdOp::INTRINSIC || Write.NumInputs != 3 ||
        Write.Inputs[0] != NdVar::cst(unsigned(Intrinsic::Msr), 2) ||
        Write.Inputs[1] !=
            NdVar::scalar(AARCH64_SYSREG_ICH_LR0_EL2 + Slot, 2) ||
        Write.Inputs[2] != NdVar::reg(a64reg::X0, 8))
      return false;
  }
  return Loaded;
}

// Without BTF, the dispatcher's incoming W1 can be passed transparently
// through a BL. Establish that *both* backends ignore it before using their
// input masks at the dispatcher. An unknown call still observes all inputs.
static void
provePutInputs(const BinaryImage &Image, const PipelineResult &Result,
               const std::map<va_t, AArch64LinuxRoutineABI> &Candidates,
               const std::map<va_t, const LowFunc *> &Selected,
               std::map<va_t, GPRFamilyMask> &Inputs) {
  va_t V2 = InvalidVA, V3 = InvalidVA;
  for (const auto &[Entry, Role] : Candidates) {
    if (Role != AArch64LinuxRoutineABI::KVMVGICPut)
      continue;
    const auto Name = Image.statedFunctionNameAt(Entry);
    if (Name != "vgic_v2_put" && Name != "vgic_v3_put")
      continue;
    auto &Slot = Name == "vgic_v2_put" ? V2 : V3;
    if (Slot != InvalidVA)
      return;
    Slot = Entry;
  }
  if (V2 == InvalidVA || V3 == InvalidVA)
    return;
  const auto Check = [&](const LowFunc &F) {
    if (!F.AnalysisOnly && lowBlocksShowEveryEntry(CallRegisterBodyView(F)) &&
        (unreadAArch64VoidArguments(Image, F) & 2))
      Inputs.emplace(F.Entry, ~GPRFamilyMask{2});
  };
  llvm::SmallVector<va_t, 2> Omitted;
  for (va_t Entry : {V2, V3}) {
    const auto It = Selected.find(Entry);
    if (It == Selected.end())
      Omitted.push_back(Entry);
    else
      Check(*It->second);
  }
  if (!Omitted.empty())
    visitOmittedCallSignatureBodies(Image, Result, Omitted, Check);
}

KernelCallEvidence::KernelCallEvidence(
    const BinaryImage &Image, const PipelineResult &Result,
    const std::map<va_t, AArch64LinuxRoutineABI> &Candidates,
    const std::map<va_t, const LowFunc *> &Selected, bool NeedVCPU) {
  auto Data = linuxKernelTypeBytes(Image);
  if (Data && !Image.isELF())
    Data = types::embeddedBTF(*Data);
  if (!Data) {
    llvm::consumeError(Data.takeError());
    return;
  }
  if (Data->empty()) {
    NoTable = true;
    if (NeedVCPU)
      provePutInputs(Image, Result, Candidates, Selected, PutInputs);
    return;
  }
  auto Table = types::indexBTFIntegerCalls(*Data, 8);
  if (!Table) {
    llvm::consumeError(Table.takeError());
    return;
  }
  Index = std::move(*Table);
}

static bool isPrintCall(const BinaryImage &Image, const LowOp &Op) {
  if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
    return false;
  const auto &ABIs = Image.AArch64LinuxKernel->RoutineABIs;
  const auto It = ABIs.find(Op.Inputs[0].Offset);
  return It != ABIs.end() && It->second == AArch64LinuxRoutineABI::Printk &&
         !Image.functionHasBytePatch(It->first);
}

// kernel/power/wakeup_reason.c returns false on allocation failure. If
// the raw printk count reaches RET without even a test, the boolean has
// been discarded. Follow only unconditional, unpatched epilogue edges.
static bool returnsPrintCount(const BinaryImage &Image, const LowFunc &Body) {
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto TouchesResult = [](const LowOp &Op) {
    const auto IsX0 = [](const NdVar &V) {
      return V.isReg() && V.Offset == a64reg::X0;
    };
    return isResultBarrier(Op) || IsX0(Op.Output) ||
           llvm::any_of(llvm::ArrayRef(Op.Inputs, Op.NumInputs), IsX0);
  };
  llvm::SmallVector<int, 4> Work;
  for (const auto &B : Body.Blocks)
    if (B.Succs.empty() && !B.Ops.empty() &&
        B.Ops.back().Opcode == NdOp::RETURN && B.Ops.back().NumInputs == 1 &&
        B.Ops.back().Inputs[0] == NdVar::reg(a64reg::X30, 8))
      Work.push_back(B.Id);
  llvm::SmallDenseSet<int, 8> Seen;
  while (!Work.empty()) {
    const int Id = Work.pop_back_val();
    if (!Seen.insert(Id).second)
      continue;
    if (size_t(Id) >= Body.Blocks.size() || Body.Blocks[Id].Id != Id)
      return false;
    const auto &B = Body.Blocks[Id];
    if (B.Succs.size() > 1 || !B.ExceptionalSuccs.empty() ||
        Kernel.mayPatchInstructions(Image, B.StartAddr, B.EndAddr) ||
        hasJumpLabel(Kernel, B.StartAddr, B.EndAddr) ||
        Image.hasBytePatchIn(B.StartAddr, B.EndAddr - B.StartAddr))
      continue;
    const auto Reverse = llvm::reverse(B.Ops);
    const auto Last = llvm::find_if(Reverse, TouchesResult);
    if (Last == Reverse.end())
      Work.append(B.Preds.begin(), B.Preds.end());
    else if (isPrintCall(Image, *Last))
      return true;
  }
  return false;
}

bool specializedWakeIRQ(const BinaryImage &Image, const LowFunc &Body) {
  if (!Body.UnprovenReturnAddresses.empty() ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Body)))
    return false;
  AArch64VoidArgumentProof Arguments;
  const auto *Effect = Arguments.add(Image, Body);
  if (!Effect ||
      !kernelInputVariant(*Effect, AArch64LinuxRoutineABI::WakeIRQInsert) ||
      !returnsPrintCount(Image, Body))
    return false;
  // A mere W0 use does not exclude forwarding an untouched X1.
  const auto Proof = Arguments.unread({});
  const auto It = Proof.find(Body.Entry);
  return It != Proof.end() && (It->second & 2);
}

// A full-width scalar conversion can compile to RET alone. A regular
// register read summary therefore sees neither an input nor an output.
// Recognize exactly the same instruction span for omitted and selected
// callees; in particular, never skip a write, a patch site or another entry.
std::optional<KernelReceiver>
kernelX0Forwarder(const BinaryImage &Image, va_t Entry, const LowFunc *Body) {
  const auto *Bytes = Image.readVA(Entry, 4);
  if (!Bytes)
    return std::nullopt;
  constexpr uint32_t Ret = 0xd65f03c0; // RET X30
  const uint32_t First = readLE<uint32_t>(Bytes);
  unsigned Size = 4;
  if (First == 0xd503245f || First == 0xd50324df) { // BTI C or JC
    Bytes = Image.readVA(Entry, 8);
    if (!Bytes || readLE<uint32_t>(Bytes + 4) != Ret ||
        Image.nextKnownFunctionEntryAfter(Entry) == Entry + 4 ||
        llvm::binary_search(Image.AArch64LinuxKernel->EmbeddedTextStarts,
                            Entry + 4))
      return std::nullopt;
    Size = 8;
  } else if (First != Ret)
    return std::nullopt;

  const auto &Kernel = *Image.AArch64LinuxKernel;
  if ((Body &&
       (Body->computedSize() != Size || !Body->hasCompleteLiftCoverage())) ||
      !Image.isCodeRange(Entry, Size) || Image.hasBytePatchIn(Entry, Size) ||
      Kernel.mayPatchInstructions(Image, Entry, Entry + Size) ||
      hasJumpLabel(Kernel, Entry, Entry + Size) ||
      !Kernel.exceptionSitesIn(Entry, Entry + Size).empty())
    return std::nullopt;
  return KernelReceiver{Entry, nullptr, KernelReceiver::Kind::X0Forwarder};
}

// A receiver may only be saved when a guarded dispatch actually needs
// it. Find a physical, full-width use of incoming X0: do not walk beyond
// a write, a call or an exceptional transfer. Seeing one such path proves
// the input exists, not that it survives any of the other paths.
static bool savesGuardedReceiver(const LowFunc &Body, const LowBlock &Arm) {
  llvm::SmallVector<int, 4> Work{Arm.Id};
  llvm::SmallDenseSet<int, 8> Seen;
  while (!Work.empty()) {
    const int Id = Work.pop_back_val();
    if (!Seen.insert(Id).second)
      continue;
    if (size_t(Id) >= Body.Blocks.size() || Body.Blocks[Id].Id != Id)
      return false;
    const auto &B = Body.Blocks[Id];
    bool Live = true;
    for (const auto &Op : B.Ops) {
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0] == NdVar::reg(a64reg::X0, 8) && Op.Output.isReg() &&
          Op.Output.Size == 8 && Op.Output.Offset >= a64reg::X19 &&
          Op.Output.Offset <= a64reg::X28)
        return true;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INDIR_BR ||
          (Op.Output.isReg() && Op.Output.Offset == a64reg::X0) ||
          (Op.Opcode == NdOp::INTRINSIC &&
           (!Op.NumInputs ||
            Op.Inputs[0] !=
                NdVar::cst(unsigned(Intrinsic::A64_LinuxAlternativeApplied),
                           2)))) {
        Live = false;
        break;
      }
    }
    if (Live)
      Work.append(B.Succs.begin(), B.Succs.end());
  }
  return false;
}

// An early exit may precede the first use of the argument. Only the
// other successor can witness that use, and it must have one entrance.
static const LowBlock *guardedArm(const LowFunc &Body) {
  const auto &Entry = Body.Blocks.front();
  if (Entry.Succs.size() != 2 || Entry.Ops.empty() ||
      Entry.Ops.back().Opcode != NdOp::COND_BR)
    return nullptr;
  bool EarlyReturn = false;
  const LowBlock *Arm = nullptr;
  for (int Id : Entry.Succs) {
    if (size_t(Id) >= Body.Blocks.size() || Body.Blocks[Id].Id != Id)
      return nullptr;
    const auto &B = Body.Blocks[Id];
    if (B.Ops.empty())
      return nullptr;
    if (B.Succs.empty()) {
      EarlyReturn = B.Ops.back().Opcode == NdOp::RETURN;
      continue;
    }
    if (B.Preds.size() != 1 || B.Preds.front() != Entry.Id)
      return nullptr;
    Arm = &B;
  }
  return EarlyReturn ? Arm : nullptr;
}

// An observer can read a byte or halfword of W0 only after a status
// check. The mask is a candidate for a narrow parameter, not an ABI.
static const LowOp *guardedMask(const LowBlock &Arm) {
  for (const auto &Op : Arm.Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2 &&
        Op.Inputs[0] == NdVar::reg(a64reg::X0, 4) &&
        (Op.Inputs[1] == NdVar::scalar(0xff, 4) ||
         Op.Inputs[1] == NdVar::scalar(0xffff, 4)))
      return &Op;
    if (Op.Output.isReg() && Op.Output.Offset == a64reg::X0)
      break;
  }
  return nullptr;
}

// With out-of-line list validation the first exit is *after* the call,
// not a bypass. X1 replaces the unused owner in X0 and the validator's
// W0 controls the following branch. This proves a candidate, never void.
static va_t checkedRecordTarget(const AArch64LinuxKernelMetadata &Kernel,
                                const LowBlock &Block, const LowOp &Move) {
  if (Move.Opcode != NdOp::COPY || Move.NumInputs != 1 ||
      Move.Inputs[0] != NdVar::reg(a64reg::X1, 8) || Move.Output.Size != 8 ||
      Block.Succs.size() != 2 || Block.Ops.back().Opcode != NdOp::COND_BR)
    return InvalidVA;
  auto Ops = llvm::ArrayRef(Block.Ops);
  const auto Branch = Ops.back().Addr;
  bool ReadsFlag = false;
  while (!Ops.empty() && Ops.back().Addr == Branch) {
    const auto &Op = Ops.back();
    ReadsFlag |= llvm::is_contained(llvm::ArrayRef(Op.Inputs, Op.NumInputs),
                                    NdVar::reg(a64reg::X0, 4));
    Ops = Ops.drop_back();
  }
  if (!ReadsFlag || Ops.empty())
    return InvalidVA;
  const auto &Call = Ops.back();
  if (Call.Opcode != NdOp::CALL || !Call.NumInputs || !Call.Inputs[0].isConst())
    return InvalidVA;
  const va_t Target = Call.Inputs[0].Offset;
  auto It = Kernel.RoutineABIs.find(Target);
  if (It == Kernel.RoutineABIs.end() ||
      It->second != AArch64LinuxRoutineABI::ListDeleteCheck)
    return InvalidVA;
  for (const auto &Op : llvm::reverse(Ops.drop_back())) {
    if (&Op == &Move)
      return Target;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Output.isReg() && Op.Output.Offset == a64reg::X0))
      return InvalidVA;
  }
  return InvalidVA;
}

static std::optional<KernelReceiver> receiverSignature(const BinaryImage &Image,
                                                       const LowFunc &Body) {
  if (Body.Blocks.size() == 1 && Body.computedSize() <= 8 &&
      Body.Blocks.front().ExceptionalPreds.empty())
    if (auto Leaf = kernelX0Forwarder(Image, Body.Entry, &Body))
      return Leaf;

  // Do not put back an argument specialized away by the compiler.
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto X0 = NdVar::reg(a64reg::X0, 8);
  bool Receiver = false, OtherInput = false;
  va_t Checked = InvalidVA;
  for (const auto &Op : Body.Blocks.front().Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      return std::nullopt;
    if (llvm::is_contained(llvm::ArrayRef(Op.Inputs, Op.NumInputs), X0)) {
      Receiver = true;
      break;
    }
    for (const auto &V : llvm::ArrayRef(Op.Inputs, Op.NumInputs))
      OtherInput |= V.isReg() && V.Offset <= a64reg::X7 && V.Size == 8;
    if (Op.Output.isReg() && Op.Output.Offset == X0.Offset) {
      Checked = checkedRecordTarget(Kernel, Body.Blocks.front(), Op);
      if (Checked == InvalidVA)
        return std::nullopt;
      break;
    }
  }
  const auto *Arm = Receiver ? nullptr : guardedArm(Body);
  const auto *Guarded = Arm && savesGuardedReceiver(Body, *Arm) ? Arm : nullptr;
  const bool Masked = Arm && !Guarded && guardedMask(*Arm);
  if (!Receiver && !Guarded && !OtherInput && !Masked)
    return std::nullopt;

  // Follow only normal exits. An exception or a call through an unknown
  // target is not a witness. Defer one possible record address to BTF.
  llvm::SmallVector<int, 4> Work;
  for (const auto &Block : Body.Blocks) {
    if (!Block.ExceptionalPreds.empty() ||
        Image.hasBytePatchIn(Block.StartAddr, Block.EndAddr - Block.StartAddr))
      return std::nullopt;
    if (!Block.Succs.empty())
      continue;
    if (Block.Ops.empty())
      return std::nullopt;
    const auto &Exit = Block.Ops.back();
    if (Exit.Opcode == NdOp::INTRINSIC && Exit.NumInputs &&
        Exit.Inputs[0] == NdVar::cst(unsigned(Intrinsic::Brk), 2))
      continue;
    if (Exit.Opcode == NdOp::CALL && Exit.NumInputs &&
        Exit.Inputs[0].isConst() &&
        libc::isNoReturnTarget(Image, Exit.Inputs[0].Offset))
      continue;
    if (Exit.Opcode != NdOp::RETURN || Exit.NumInputs != 1 ||
        Exit.Inputs[0] != NdVar::reg(a64reg::X30, 8))
      return std::nullopt;
    Work.push_back(Block.Id);
  }
  bool Printed = false, Incoming = false, DistinctCalls = false;
  bool Indirect = false;
  const LowOp *Field = nullptr;
  va_t Direct = InvalidVA;
  llvm::SmallDenseSet<int, 8> Seen;
  while (!Work.empty()) {
    const int Id = Work.pop_back_val();
    if (!Seen.insert(Id).second)
      continue;
    if (size_t(Id) >= Body.Blocks.size() || Body.Blocks[Id].Id != Id)
      return std::nullopt;
    const auto &Block = Body.Blocks[Id];
    bool Defined = false;
    auto Ops = llvm::ArrayRef(Block.Ops);
    while (!Ops.empty()) {
      const auto &Op = Ops.back();
      Ops = Ops.drop_back();
      if (Op.Opcode == NdOp::INDIR_CALL) {
        // Not a witness. A separate direct call and an untouched exit
        // are necessary even when the cleanup also invokes a callback.
        Indirect = true;
        Defined = true;
        break;
      }
      if (Op.Opcode == NdOp::CALL) {
        if (!Op.NumInputs || !Op.Inputs[0].isConst())
          return std::nullopt;
        if (isPrintCall(Image, Op))
          Printed = true;
        else {
          const va_t Target = Op.Inputs[0].Offset;
          if (Image.functionHasBytePatch(Target))
            return std::nullopt;
          DistinctCalls |= Direct != InvalidVA && Direct != Target;
          Direct = Target;
        }
        Defined = true;
        break;
      }
      if (!Op.Output.isReg() || Op.Output.Offset != X0.Offset)
        continue;

      if (!Field && Op.Opcode == NdOp::INT_ADD && Op.Output == X0 &&
          Op.NumInputs == 2 && Op.Inputs[1].isConst()) {
        Field = &Op;
        Defined = true;
        break;
      }

      // A warning path may preserve the receiver across printk. Require
      // full-width copies via one untouched callee-saved register in this
      // block, then keep tracing the original X0 before the save.
      if (Op.Opcode != NdOp::COPY || Op.Output != X0 || Op.NumInputs != 1 ||
          Ops.empty() || !isPrintCall(Image, Ops.back()))
        return std::nullopt;
      const auto Saved = Op.Inputs[0];
      if (!Saved.isReg() || Saved.Size != X0.Size ||
          Saved.Offset < a64reg::X19 || Saved.Offset > a64reg::X28)
        return std::nullopt;
      Ops = Ops.drop_back();
      while (!Ops.empty() && Ops.back().Opcode == NdOp::COPY &&
             Ops.back().Output.isReg() &&
             Ops.back().Output.Offset != Saved.Offset)
        Ops = Ops.drop_back();
      if (Ops.empty())
        return std::nullopt;
      const auto &Save = Ops.back();
      if (Save.Opcode != NdOp::COPY || Save.Output != Saved ||
          Save.NumInputs != 1 || Save.Inputs[0] != X0 ||
          Kernel.mayPatchInstructions(Image, Save.Addr, Op.Addr + 4) ||
          hasJumpLabel(Kernel, Save.Addr, Op.Addr + 4))
        return std::nullopt;
      Printed = true;
      Ops = Ops.drop_back();
    }
    if (Defined)
      continue;
    // Only the immediate return edge may bypass both calls. Reaching
    // the save itself backwards without a call proves a second bypass.
    if (&Block == Guarded)
      return std::nullopt;
    if (Block.Preds.empty()) {
      if (&Block != &Body.Blocks.front())
        return std::nullopt;
      Incoming = true;
    }
    Work.append(Block.Preds.begin(), Block.Preds.end());
  }
  if (Masked && Incoming && !Printed && !Indirect && !Field &&
      Direct != InvalidVA)
    return KernelReceiver{Body.Entry, &Body};
  if (!Guarded && !Printed && Direct != InvalidVA &&
      (Incoming ||
       (Direct == Checked && !DistinctCalls && !Indirect && !Field)))
    return KernelReceiver{Body.Entry, &Body,
                          KernelReceiver::Kind::RecordCleanup, 0, Field};
  if (Indirect || Field || (!Receiver && !Guarded))
    return std::nullopt;
  if (!Guarded && Printed && Direct == InvalidVA)
    return KernelReceiver{Body.Entry};
  if (Incoming == (Guarded != nullptr) && !Printed && DistinctCalls)
    return KernelReceiver{Body.Entry, &Body};
  return std::nullopt;
}

// Match an actual input dereference before its carrier is overwritten.
// LowIR temporaries are local to one instruction: follow only that LDR's
// base copy and optional constant displacement, never a previous use of
// the same temporary or a pointer loaded through the incoming pointer.
static bool
inputLoad(const LowFunc &Body,
          llvm::function_ref<bool(unsigned, uint64_t, const LowOp &)> Accept) {
  const auto Ops = llvm::ArrayRef(Body.Blocks.front().Ops);
  unsigned Written = 0;
  for (const auto &[I, Op] : llvm::enumerate(Ops)) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode == NdOp::INTRINSIC && !linkStackAuth(Op, Intrinsic::Pacia) &&
         !linkStackAuth(Op, Intrinsic::Pacib)))
      break;
    if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 && Op.Output.Size) {
      auto Before = Ops.take_front(I);
      auto Base = Op.Inputs[0];
      uint64_t Offset = 0;
      const auto DefinesBase = [&](NdOp Code) {
        return Base.isTemp() && Base.Size == 8 && !Before.empty() &&
               Before.back().Addr == Op.Addr && Before.back().Opcode == Code &&
               Before.back().Output == Base;
      };
      if (DefinesBase(NdOp::INT_ADD) && Before.back().NumInputs == 2 &&
          Before.back().Inputs[1].isConst()) {
        Offset = Before.back().Inputs[1].Offset;
        Base = Before.back().Inputs[0];
        Before = Before.drop_back();
      }
      if (DefinesBase(NdOp::COPY) && Before.back().NumInputs == 1)
        Base = Before.back().Inputs[0];
      if (Base.isReg() && Base.Size == 8 && Base.Offset <= a64reg::X7 &&
          !(Written & (1u << (Base.Offset / 8))) &&
          Accept(Base.Offset / 8, Offset, Op))
        return true;
    }
    if (Op.Output.isReg() && Op.Output.Offset <= a64reg::X7)
      Written |= 1u << (Op.Output.Offset / 8);
  }
  return false;
}

// Prefilter only. The declaration and the actual use of X8 as an
// address are checked independently. Never follow a scratch definition.
static bool takesResultAddress(const LowBlock &Entry) {
  for (const auto &Op : Entry.Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode == NdOp::INTRINSIC && !linkStackAuth(Op, Intrinsic::Pacia) &&
         !linkStackAuth(Op, Intrinsic::Pacib) &&
         (!Op.NumInputs ||
          Op.Inputs[0] != NdVar::cst(unsigned(Intrinsic::Mrs), 2))))
      break;
    if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::STORE) &&
        llvm::is_contained(llvm::ArrayRef(Op.Inputs, Op.NumInputs),
                           NdVar::reg(a64reg::X8, 8)))
      return true;
    if (Op.Output.isReg() && Op.Output.Offset == a64reg::X8)
      break;
  }
  return false;
}

// A scalar-to-record leaf may borrow W0 for a multiplier or comparison.
// There is no call boundary to distinguish that scratch value from a
// deliberate status. Require a consumed definition, a later write through
// unmodified X1, and a complete object. The BTF definition (including its
// exact record extent) is checked separately, never inferred here.
static uint32_t writtenRecord(const LowBlock &B) {
  const auto Ops = llvm::ArrayRef(B.Ops);
  if (Ops.size() < 2 || Ops[Ops.size() - 2].Opcode != NdOp::STORE ||
      !B.Succs.empty() || !B.ExceptionalSuccs.empty() ||
      Ops.back().Opcode != NdOp::RETURN || Ops.back().NumInputs != 1 ||
      Ops.back().Inputs[0] != NdVar::reg(a64reg::X30, 8))
    return 0;
  unsigned Written = 0;
  bool Scalar = false, Consumed = false;
  va_t Definition = InvalidVA;
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 8> Fields;
  // The address temporaries in LowIR are private to the instruction.
  // STP can advance the address once between its two stores.
  va_t Address = InvalidVA;
  NdVar Base;
  uint32_t Offset = 0;
  for (const auto &Op : Ops.drop_back()) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::LOAD)
      return 0;
    const bool Start = Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                       Op.Inputs[0] == NdVar::reg(a64reg::X1, 8) &&
                       Op.Output.isTemp() && Op.Output.Size == 8;
    for (const auto &V : llvm::ArrayRef(Op.Inputs, Op.NumInputs)) {
      if (!V.isReg() || V.Offset > a64reg::SP)
        continue;
      if (V.Offset == a64reg::X0) {
        if (Definition == InvalidVA)
          Scalar |= V.Size == 8;
        else if (Definition != Op.Addr)
          Consumed = true;
      } else if (V.Offset == a64reg::X1) {
        if (!Start)
          return 0;
      } else if (!(Written & (1u << (V.Offset / 8)))) {
        return 0;
      }
    }
    if (Op.Output.isReg() && Op.Output.Offset <= a64reg::SP) {
      if (Op.Output.Offset == a64reg::X1 || Op.Output.Size < 4)
        return 0;
      if (Op.Output.Offset == a64reg::X0) {
        Consumed = false;
        Definition = Op.Addr;
      }
      Written |= 1u << (Op.Output.Offset / 8);
    }
    if (Start) {
      Address = Op.Addr;
      Base = Op.Output;
      Offset = 0;
    } else if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
               Op.Addr == Address && Op.Inputs[0] == Base &&
               Op.Inputs[1].isConst() && Op.Output.isTemp() &&
               Op.Output.Size == 8 &&
               Op.Inputs[1].Offset <= UINT32_MAX - Offset) {
      Offset += Op.Inputs[1].Offset;
      Base = Op.Output;
    } else if (Op.Opcode == NdOp::STORE) {
      if (Op.NumInputs != 2 || Op.Addr != Address || Op.Inputs[0] != Base ||
          !Op.Inputs[1].Size || Op.Inputs[1].Size > UINT32_MAX - Offset)
        return 0;
      Fields.emplace_back(Offset, Offset + Op.Inputs[1].Size);
    } else {
      Address = InvalidVA;
    }
  }
  if (!Scalar || !Consumed)
    return 0;
  llvm::sort(Fields);
  uint32_t End = 0;
  for (const auto &[Start, Next] : Fields) {
    if (Start != End)
      return 0;
    End = Next;
  }
  return End;
}

std::optional<KernelReceiver> kernelReceiver(const BinaryImage &Image,
                                             const LowFunc &Body) {
  if (Body.AnalysisOnly || Body.Blocks.empty() ||
      Body.Blocks.front().StartAddr != Body.Entry ||
      !Body.Blocks.front().Preds.empty() ||
      !Body.UnprovenReturnAddresses.empty() ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Body)) ||
      Image.functionHasBytePatch(Body.Entry))
    return std::nullopt;

  if (auto Receiver = receiverSignature(Image, Body))
    return Receiver;
  if (!Body.Blocks.front().ExceptionalPreds.empty())
    return std::nullopt;
  if (takesResultAddress(Body.Blocks.front()))
    return KernelReceiver{Body.Entry, &Body,
                          KernelReceiver::Kind::ResultStorage};
  // A load can be proved even if the control flow is not a call join.
  if (inputLoad(Body, [](unsigned, uint64_t, const LowOp &) { return true; }))
    return KernelReceiver{Body.Entry, &Body, KernelReceiver::Kind::LoadsOnly};
  if (Body.Blocks.size() == 1) {
    const auto &Entry = Body.Blocks.front();
    const auto Bytes = writtenRecord(Entry);
    if (Bytes > 2 * sizeof(uint64_t) &&
        !Image.hasBytePatchIn(Body.Entry, Entry.EndAddr - Body.Entry) &&
        preservesTrackingInputs(Image, Body.Entry, Entry.EndAddr))
      return KernelReceiver{Body.Entry, nullptr,
                            KernelReceiver::Kind::RecordWriter, Bytes};
  }
  return std::nullopt;
}

static TypeRef scalarType(types::BTFScalarParameter P) {
  using Kind = types::BTFScalarParameter::Kind;
  return P.Type == Kind::Pointer
             ? NdType::makePtr()
             : NdType::makeInt(P.Bytes, P.Type == Kind::Signed);
}

// The mask in the guard proves only that read. A later observation of the
// incoming W register, including forwarding to an unknown call, still needs
// its upper bytes. A known nullary call does not kill those bytes.
static bool unobservedAfterGuard(const LowFunc &Body, unsigned Inputs,
                                 llvm::ArrayRef<va_t> NullaryCalls,
                                 llvm::SmallVectorImpl<va_t> &RequireUnary,
                                 const LowOp *Mask) {
  llvm::SmallVector<unsigned, 16> Seen(Body.Blocks.size(), 0);
  llvm::SmallVector<std::pair<int, unsigned>, 4> Work;
  for (int Id : Body.Blocks.front().Succs)
    Work.emplace_back(Id, Inputs);
  while (!Work.empty()) {
    auto [Id, Live] = Work.pop_back_val();
    if (size_t(Id) >= Body.Blocks.size() || Body.Blocks[Id].Id != Id)
      return false;
    Live &= ~Seen[Id];
    if (!Live)
      continue;
    Seen[Id] |= Live;
    const auto &B = Body.Blocks[Id];
    for (const auto &Op : B.Ops) {
      if (Op.Opcode == NdOp::INDIR_CALL)
        return false;
      if (Op.Opcode == NdOp::CALL) {
        if (!Op.NumInputs || !Op.Inputs[0].isConst())
          return false;
        const auto Target = Op.Inputs[0].Offset;
        if (!llvm::binary_search(NullaryCalls, Target)) {
          // Only an independently bound unary receiver can rule out
          // forwarding a higher register. Do not assume it is clobbered:
          // a later use must still be checked.
          if ((Live & 1) || Op.NumInputs != 1)
            return false;
          RequireUnary.push_back(Target);
        }
      }
      if (&Op != Mask)
        for (const auto &V : llvm::ArrayRef(Op.Inputs, Op.NumInputs))
          if (V.isReg() && V.Offset <= a64reg::X7 &&
              (Live & (1u << (V.Offset / 8))))
            return false;
      if (Op.Output.isReg() && Op.Output.Offset <= a64reg::X7 &&
          Op.Output.Size >= 4)
        Live &= ~(1u << (Op.Output.Offset / 8));
      if (!Live)
        break;
    }
    if (Live)
      for (int Next : B.Succs)
        Work.emplace_back(Next, Live);
  }
  return true;
}

// An inlined release can leave &object->refs on the non-final decrement.
// Prove that the first operand still holds the saved incoming pointer.
// A reload in the epilogue cannot reach the use.
static bool savedRecordInput(const LowFunc &Body, const LowOp &Use,
                             unsigned Slot) {
  const auto Saved = Use.Inputs[0];
  if (!Saved.isReg() || Saved.Size != 8 || Saved.Offset < a64reg::X19 ||
      Saved.Offset > a64reg::X28)
    return false;
  const auto Source = NdVar::reg(a64reg::X0 + 8 * Slot, 8);
  bool Copied = false;
  for (const auto &Block : Body.Blocks) {
    if (Block.Succs.empty() &&
        !llvm::any_of(Block.Ops, [&](const LowOp &Op) { return &Op == &Use; }))
      continue;
    for (const auto &Op : Block.Ops) {
      if (!Copied && &Block == &Body.Blocks.front() &&
          (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           (Op.Output.isReg() && Op.Output.Offset == Source.Offset)))
        return false;
      if (&Op == &Use) {
        if (!Copied)
          return false;
        if (Block.Succs.empty())
          break;
      }
      if (!Op.Output.isReg() || Op.Output.Offset != Saved.Offset)
        continue;
      if (Copied || &Block != &Body.Blocks.front() || Op.Opcode != NdOp::COPY ||
          Op.Output != Saved || Op.NumInputs != 1 || Op.Inputs[0] != Source)
        return false;
      Copied = true;
    }
  }
  return Copied;
}

// An optional cleanup leaves its own X0 beside the status tested before
// the cleanup. Do not infer void from this pattern. Require this build's
// unique declaration and the actual incoming widths before the first call.
static bool joinedVoidSignature(
    llvm::ArrayRef<types::BTFScalarParameter> Parameters,
    const KernelReceiver &Candidate, llvm::ArrayRef<va_t> NullaryCalls,
    llvm::SmallVectorImpl<va_t> &RequireUnary, SourceFunctionTypeHint &Hint) {
  using Kind = types::BTFScalarParameter::Kind;
  const auto &Body = *Candidate.Body;
  const bool Cleanup = Candidate.Mode == KernelReceiver::Kind::RecordCleanup;
  if (Parameters.empty())
    return false;
  const LowOp *Mask = nullptr;
  if (Cleanup) {
    const auto Bytes = Parameters.back().WritableStructBytes;
    if (!Bytes)
      return false;
    if (const auto *Field = Candidate.Field) {
      const auto Offset = Field->Inputs[1].Offset;
      if (!Offset || Offset >= Bytes ||
          !savedRecordInput(Body, *Field, Parameters.size() - 1))
        return false;
    }
  } else if (const auto &P = Parameters.front(); P.Type != Kind::Pointer) {
    const auto *Arm = guardedArm(Body);
    if (Parameters.size() != 1 || P.Type != Kind::Unsigned ||
        (P.Bytes != 1 && P.Bytes != 2) || !Arm)
      return false;
    Mask = guardedMask(*Arm);
    if (!Mask || Mask->Inputs[1] != NdVar::scalar((1u << (8 * P.Bytes)) - 1, 4))
      return false;
  }

  unsigned Written = 0, Read = 0, Narrow = 0;
  for (const auto &Op : Body.Blocks.front().Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    for (const auto &V : llvm::ArrayRef(Op.Inputs, Op.NumInputs)) {
      if (!V.isReg() || V.Offset > a64reg::X8)
        continue;
      const unsigned Slot = V.Offset / 8;
      if (Written & (1u << Slot))
        continue;
      if (Slot >= Parameters.size())
        return false;
      const auto &P = Parameters[Slot];
      if (P.Bytes < 4) {
        if (P.Type != Kind::Unsigned || (P.Bytes != 1 && P.Bytes != 2) ||
            V.Size != 4 || Op.Opcode != NdOp::INT_AND || Op.NumInputs != 2 ||
            Op.Inputs[0] != V ||
            Op.Inputs[1] != NdVar::scalar((1u << (8 * P.Bytes)) - 1, 4))
          return false;
        Narrow |= 1u << Slot;
      } else if (V.Size != P.Bytes)
        return false;
      else if (Cleanup && P.Bytes == 4)
        Narrow |= 1u << Slot;
      Read |= 1u << Slot;
    }
    if (Op.Output.isReg() && Op.Output.Offset <= a64reg::X8)
      Written |= 1u << (Op.Output.Offset / 8);
  }
  if (Cleanup) {
    // An unused leading owner does not move the record pointer from X1
    // to X0. Check both a skipped owner and a W0 status up to the first
    // overwrite instead of leaking either one into a later call.
    if (!(Read & 1)) {
      if (Parameters.size() < 2 || !Parameters.front().WritableStructBytes)
        return false;
      Read |= 1;
      Narrow |= 1;
    }
  } else if (Mask) {
    if ((Read | Written) & 1)
      return false;
    Read = Narrow = 1;
  } else if (!(Read & 1)) {
    const auto *Arm = guardedArm(Body);
    if (!Arm || !savesGuardedReceiver(Body, *Arm))
      return false;
    Read |= 1; // An unmodified X0 reaches a save on the guarded arm.
  } else if (Narrow) {
    return false;
  }
  if (Read != (1u << Parameters.size()) - 1 ||
      ((Narrow & ~Written) &&
       !unobservedAfterGuard(Body, Narrow & ~Written, NullaryCalls,
                             RequireUnary, Mask)))
    return false;
  Hint.ReturnType = NdType::makeVoid();
  for (const auto &[I, P] : llvm::enumerate(Parameters)) {
    if (!(Narrow & (1u << I)) && P.Bytes != 4 && P.Bytes != 8)
      return false;
    Hint.Parameters.push_back({"arg" + std::to_string(I), scalarType(P)});
  }
  return true;
}

// inet{,6}_hashtables.h: removing hashinfo shifts every subsequent
// register and stack argument. The same name is used for both layouts.
static bool inetLookupSignature(const types::BTFIntegerCallIndex &Index,
                                llvm::StringRef Name,
                                AArch64LinuxRoutineABI ABI,
                                SourceFunctionTypeHint &Hint) {
  const bool Listener = aarch64LinuxInetListener(ABI);
  const unsigned Count = Listener ? 9 : 7;
  const auto Decl = types::btfReceiverDefinition(Index, Name, "net", Count + 1);
  if (!Decl || Decl->ResultBytes != 8 ||
      (Decl->Widths.size() != Count && Decl->Widths.size() != Count + 1))
    return false;
  const auto Int = NdType::makeInt(4, true);
  const auto Port = NdType::makeInt(2, false);
  const auto Address =
      ABI == AArch64LinuxRoutineABI::Inet6LookupListener ||
              ABI == AArch64LinuxRoutineABI::Inet6LookupEstablished
          ? NdType::makePtr(NdType::makeNamedRecord("in6_addr"))
          : NdType::makeInt(4, false);
  Hint.ReturnType = NdType::makePtr(NdType::makeNamedRecord("sock"));
  Hint.Parameters = {{"net", NdType::makePtr(NdType::makeNamedRecord("net"))}};
  if (Decl->Widths.size() == Count + 1)
    Hint.Parameters.push_back(
        {"hashinfo",
         NdType::makePtr(NdType::makeNamedRecord("inet_hashinfo"))});
  if (Listener) {
    Hint.Parameters.push_back(
        {"skb", NdType::makePtr(NdType::makeNamedRecord("sk_buff"))});
    Hint.Parameters.push_back({"doff", Int});
  }
  Hint.Parameters.insert(Hint.Parameters.end(), {{"saddr", Address},
                                                 {"sport", Port},
                                                 {"daddr", Address},
                                                 {"hnum", Port},
                                                 {"dif", Int},
                                                 {"sdif", Int}});
  llvm::SmallVector<llvm::StringRef, 10> Records;
  for (auto [I, P] : llvm::enumerate(Hint.Parameters)) {
    if (P.Type->Size != Decl->Widths[I])
      return false;
    Records.push_back(P.Type->Pointee
                          ? llvm::StringRef(P.Type->Pointee->SourceName)
                          : llvm::StringRef());
  }
  if (!types::btfMatchesRecordPointers(Index, Name, "sock", Records))
    return false;
  // Authenticate the source halfwords first, then model the full W carriers
  // forwarded by these assembly-level calls. Neither port lives on the stack.
  const auto Word = NdType::makeInt(4, false);
  for (auto &P : Hint.Parameters)
    if (P.Type == Port)
      P.Type = Word;
  return true;
}

// The compiler can drop the final unused input of a concrete implementation
// even though every invocation through the operations table supplies it.
// Match the field type in this build, not the number of live registers.
static bool methodSignature(const types::BTFIntegerCallIndex &Index,
                            llvm::StringRef Name, AArch64LinuxRoutineABI ABI,
                            SourceFunctionTypeHint &Hint) {
  std::optional<types::BTFMatchedSignature> Method;
  if (ABI == AArch64LinuxRoutineABI::KVMStage2Map) {
    // KVM_PGT_FN selects either definition at the same call site.
    Method = types::btfPairedDefinition(Index, Name, "kvm_pgtable_stage2_map",
                                        8, "kvm_pgtable");
  } else {
    auto Member = Name.drop_front(llvm::StringRef("pviommu_").size());
    if (Member == "domain_free")
      Member = "free";
    Method =
        types::btfMethodDefinition(Index, Name, "iommu_domain_ops", Member, 8);
    if (!Method)
      Method = types::btfMethodDefinition(Index, Name, "iommu_ops", Member, 8);
  }
  if (!Method)
    return false;
  Hint.ReturnType =
      Method->Result ? scalarType(*Method->Result) : NdType::makeVoid();
  for (auto [I, P] : llvm::enumerate(Method->Parameters))
    Hint.Parameters.push_back({"arg" + std::to_string(I), scalarType(P)});
  return true;
}

// include/asm-generic/io.h: the read trace runs before a value exists.
// Both generations pass the access site, but only the newer one also
// passes the caller's return address. A live register is not proof of it.
static bool mmioTraceSignature(const types::BTFIntegerCallIndex &Index,
                               llvm::StringRef Name, bool HasValue,
                               SourceFunctionTypeHint &Hint) {
  using Kind = types::BTFScalarParameter::Kind;
  const unsigned Width = HasValue ? 1 : 0;
  const auto Args = types::btfVoidParameters(Index, Name, Width + 4);
  if (!Args || Args->size() < Width + 3)
    return false;
  static constexpr const char *Names[] = {"val", "width", "addr", "caller_addr",
                                          "caller_addr0"};
  for (const auto &[I, P] : llvm::enumerate(*Args)) {
    const auto KindAt = I == Width + 1 ? Kind::Pointer : Kind::Unsigned;
    if (P.Type != KindAt || P.Bytes != (I == Width ? 1 : 8))
      return false;
    Hint.Parameters.push_back({Names[HasValue ? I : I + 1], scalarType(P)});
  }
  Hint.ReturnType = NdType::makeVoid();
  return true;
}

// The trace zero-extends the device value to u64; STR[BH] may consume
// only its low part. Follow only operations preserving all the stored bits.
static MedVar lowSource(llvm::ArrayRef<MedOp> Ops, MedVar V, unsigned Bits) {
  for (const MedOp &Op : llvm::reverse(Ops)) {
    if (V.isConst())
      break;
    if (Op.Dead || Op.Output != V || Op.Output.Size != V.Size)
      continue;
    if (!Op.NumInputs)
      break;
    // MOV Wn, #imm can feed a 64-bit STR Xn and a separate W0 setup.
    const auto &Source = Op.Inputs[0];
    if (Source.Size * 8 < Bits) {
      if (Op.Opcode == NdOp::INT_ZEXT && Source.isConst())
        return MedVar::makeConst(
            Source.ConstVal & llvm::maskTrailingOnes<uint64_t>(Source.Size * 8),
            V.Size);
      break;
    }
    if (Op.Opcode == NdOp::SUBBYTES) {
      if (!Op.Inputs[1].isConst() || Op.Inputs[1].ConstVal)
        break;
    } else if (Op.Opcode == NdOp::INT_AND) {
      const auto Mask = llvm::maskTrailingOnes<uint64_t>(Bits);
      if (!Op.Inputs[1].isConst() || (Op.Inputs[1].ConstVal & Mask) != Mask)
        break;
    } else if (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT &&
               Op.Opcode != NdOp::INT_SEXT)
      break;
    V = Source;
  }
  return V;
}

static MedOp *tracedStore(MedFunc &F, MedBlock &Block, size_t Index) {
  const auto &Inputs = Block.Ops[Index].Inputs;
  const auto &Addr = Inputs[3];
  if (Addr.Id < 0 || Addr.Size != 8)
    return nullptr;
  auto Ops = llvm::MutableArrayRef(Block.Ops).take_front(Index);
  const auto Width = lowSource(Ops, Inputs[2], 8);
  if (!Width.isConst())
    return nullptr;
  const unsigned Bits = Width.ConstVal & 0xff;
  if (Bits != 8 && Bits != 16 && Bits != 32 && Bits != 64)
    return nullptr;
  auto Value = Inputs[1];
  // The static key may put the hook alone on a side edge. Never pick
  // one arm of a join or look past another write or call.
  for (bool InPred = false;; InPred = true) {
    Value = lowSource(Ops, Value, Bits);
    for (auto &Op : llvm::reverse(Ops)) {
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        return nullptr;
      if (Op.Opcode != NdOp::STORE)
        continue;
      if (Op.MemoryOrdering != NdMemoryOrdering::None || Op.Inputs[0] != Addr ||
          Op.Inputs[0].Size != Addr.Size || Op.Inputs[1].Size * 8 != Bits)
        return nullptr;
      const auto Stored =
          lowSource(Ops.take_front(&Op - Ops.data()), Op.Inputs[1], Bits);
      if (Stored.isConst() && Value.isConst()) {
        const auto Mask = llvm::maskTrailingOnes<uint64_t>(Bits);
        return ((Stored.ConstVal ^ Value.ConstVal) & Mask) ? nullptr : &Op;
      }
      return Stored.Id >= 0 && Stored == Value && Stored.Size == Value.Size
                 ? &Op
                 : nullptr;
    }
    if (InPred || Block.Preds.size() != 1 || !Block.ExceptionalPreds.empty() ||
        Block.Preds.front() == Block.Id)
      return nullptr;
    const auto Pred = Block.Preds.front();
    if (static_cast<size_t>(Pred) >= F.Blocks.size() ||
        F.Blocks[Pred].Id != Pred || !F.Blocks[Pred].ExceptionalSuccs.empty())
      return nullptr;
    Ops = F.Blocks[Pred].Ops;
  }
}

void observeMMIOWrites(MedFunc &Func, va_t PostWrite) {
  if (Func.SkippedSSA || !Func.CompleteLiftCoverage)
    return;
  for (auto &Block : Func.Blocks)
    for (const auto &[Index, Op] : llvm::enumerate(Block.Ops))
      if (Op.Opcode == NdOp::CALL && !Op.Dead && Op.SourceCallHint &&
          (Op.NumInputs == 5 || Op.NumInputs == 6) && Op.Inputs[0].isConst() &&
          Op.Inputs[0].ConstVal == PostWrite)
        if (auto *Store = tracedStore(Func, Block, Index))
          Store->SourceObserved = true;
}

static bool tableSignature(const types::BTFIntegerCallIndex &Index,
                           llvm::StringRef Name, AArch64LinuxRoutineABI ABI,
                           SourceFunctionTypeHint &Hint) {
  using Role = AArch64LinuxRoutineABI;
  if (aarch64LinuxInetLookup(ABI))
    return inetLookupSignature(Index, Name, ABI, Hint);
  if (aarch64LinuxMMIOTrace(ABI))
    return mmioTraceSignature(Index, Name, ABI != Role::LogReadMMIO, Hint);
  if (ABI == Role::KVMStage2Map ||
      (ABI == Role::KVMGuestSMCCC && Name.starts_with("pviommu_")))
    return methodSignature(Index, Name, ABI, Hint);
  if (ABI == Role::KVMStage2Unmap || ABI == Role::KVMStage2Split) {
    // The map path keeps unrelated live words across these calls. Their
    // C interface takes a receiver and a range, not the full HVC bank.
    const bool Split = ABI == Role::KVMStage2Split;
    const llvm::StringRef Receiver = Split ? "kvm_vcpu" : "kvm_pgtable";
    const auto Decl = types::btfReceiverDefinition(Index, Name, Receiver, 3);
    if (!Decl || Decl->ResultBytes != 4 || Decl->Widths.size() != 3 ||
        Decl->Widths[1] != 8 || Decl->Widths[2] != 8 ||
        !types::btfMatchesRecordPointers(Index, Name, {}, {Receiver, "", ""}))
      return false;
    const auto Word = NdType::makeInt(8, false);
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{Split ? "vcpu" : "pgt", NdType::makePtr()},
                       {Split ? "addr" : "start", Word},
                       {Split ? "size" : "end", Word}};
    return true;
  }
  if (ABI == Role::KVMIOMMUInitHyp) {
    // Host C API, not the native HVC's argument list. Older kernels also
    // take an unsigned long initialization argument.
    const auto Decl =
        types::btfReceiverDefinition(Index, Name, "kvm_iommu_ops", 3);
    constexpr llvm::StringRef Types[] = {"kvm_iommu_ops", "kvm_hyp_memcache",
                                         ""};
    if (!Decl || Decl->ResultBytes != 4 || Decl->Widths.size() < 2 ||
        Decl->Widths.back() != 8 ||
        !types::btfMatchesRecordPointers(
            Index, Name, {},
            llvm::ArrayRef(Types).take_front(Decl->Widths.size())))
      return false;
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"hyp_ops", NdType::makePtr()},
                       {"atomic_mc", NdType::makePtr()}};
    if (Decl->Widths.size() == 3)
      Hint.Parameters.push_back({"init_arg", NdType::makeInt(8, false)});
    return true;
  }
  // The guest protocol specifies the HVC operands, not the surrounding
  // C function. Only the nullary void hooks discard the status here.
  if (ABI == Role::KVMGuestSMCCC) {
    if (!types::btfVoidParameters(Index, Name, 0))
      return false;
    Hint.ReturnType = NdType::makeVoid();
    return true;
  }
  if (ABI != Role::KVMHostDonateGuestSGList)
    return false;

  // Some kernels return additional information through an SMCCC result
  // pointer. The same helper name is also used for the two-argument form.
  const auto Decl = types::btfReceiverDefinition(Index, Name, "kvm_vcpu", 3);
  constexpr llvm::StringRef Records[] = {"kvm_vcpu", "list_head",
                                         "arm_smccc_res"};
  if (!Decl || Decl->ResultBytes != 4 || Decl->Widths.size() < 2 ||
      !types::btfMatchesRecordPointers(
          Index, Name, {},
          llvm::ArrayRef(Records).take_front(Decl->Widths.size())))
    return false;
  Hint.ReturnType = NdType::makeInt(4, true);
  Hint.Parameters = {
      {"vcpu", NdType::makePtr(NdType::makeNamedRecord("kvm_vcpu"))},
      {"ppages", NdType::makePtr(NdType::makeNamedRecord("list_head"))}};
  if (Decl->Widths.size() == 3)
    Hint.Parameters.push_back(
        {"res", NdType::makePtr(NdType::makeNamedRecord("arm_smccc_res"))});
  return true;
}

// Some raw Images have no unwind table. Only consult a compressed name
// for a complete, already selected body whose own entry signs LR
// and whose ordinary exits authenticate it with the same key and SP.
static bool hasSignedExits(const LowFunc &Body) {
  const auto &First = Body.Blocks.front().Ops.front();
  const bool AKey = linkStackAuth(First, Intrinsic::Pacia);
  if (First.Addr != Body.Entry ||
      (!AKey && !linkStackAuth(First, Intrinsic::Pacib)))
    return false;
  const auto Auth = AKey ? Intrinsic::Autia : Intrinsic::Autib;
  bool HasReturn = false;
  for (const auto &Block : Body.Blocks) {
    if (Block.StartAddr < Body.Entry)
      return false;
    const auto Ops = llvm::ArrayRef(Block.Ops);
    if (Ops.empty() || Ops.back().Opcode != NdOp::RETURN)
      continue;
    HasReturn = true;
    if (Ops.size() < 2 || !linkStackAuth(Ops[Ops.size() - 2], Auth))
      return false;
  }
  return HasReturn;
}

// A kref cleanup passes a list field to the validator and the original
// device to the release callback. Require both X0 definitions in their
// respective call blocks; never carry X0 across a call or a join.
static bool validatesAndReleasesDevice(const BinaryImage &Image,
                                       const LowFunc &Body) {
  const auto &Roles = Image.AArch64LinuxKernel->RoutineABIs;
  const LowOp *Node = nullptr, *Receiver = nullptr;
  for (const auto &Block : Body.Blocks) {
    const LowOp *Arg = nullptr;
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode == NdOp::INDIR_CALL) {
        if (Receiver || !Arg || Arg->Opcode != NdOp::COPY ||
            Arg->NumInputs != 1)
          return false;
        Receiver = Arg;
        Arg = nullptr;
      } else if (Op.Opcode == NdOp::CALL) {
        if (Op.NumInputs && Op.Inputs[0].isConst()) {
          const auto Target = Op.Inputs[0].Offset;
          if (auto It = Roles.find(Target);
              It != Roles.end() &&
              It->second == AArch64LinuxRoutineABI::ListDeleteCheck) {
            if (Node || !Arg || Arg->Opcode != NdOp::INT_ADD ||
                Arg->NumInputs != 2 || !Arg->Inputs[1].isConst() ||
                !Arg->Inputs[1].Offset || Image.functionHasBytePatch(Target))
              return false;
            Node = Arg;
          }
        }
        Arg = nullptr;
      } else if (Op.Output.isReg() && Op.Output.Offset == a64reg::X0) {
        Arg = Op.Output.Size == 8 ? &Op : nullptr;
      }
    }
  }
  return Node && Receiver && Node->Inputs[0] == Receiver->Inputs[0] &&
         savedRecordInput(Body, *Node, 0) &&
         savedRecordInput(Body, *Receiver, 0);
}

// Android 12 common kernels can omit BTF entirely. The source contracts
// in drivers/remoteproc/remoteproc_core.c and drivers/dma/dmaengine.c are
// different: the former passes its second argument to list_del, whereas
// the latter saves its only argument for an optional release callback.
// Require the actual out-of-line validation in the signed cleanup body.
// The caller checks all label spellings before publishing either contract.
static bool android12ListCleanup(const BinaryImage &Image, llvm::StringRef Name,
                                 const LowFunc &Body,
                                 SourceFunctionTypeHint &Hint) {
  const bool Second = Name == "rproc_remove_subdev";
  if ((!Second && Name != "dma_device_put") || !hasSignedExits(Body))
    return false;
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto &Entry = Body.Blocks.front();
  const auto Source = NdVar::reg(Second ? a64reg::X1 : a64reg::X0, 8);
  unsigned Written = 0;
  va_t Checked = InvalidVA;
  for (const auto &Op : Entry.Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    for (const auto &V : llvm::ArrayRef(Op.Inputs, Op.NumInputs))
      if (V.isReg() && V.Offset <= a64reg::X8 &&
          !(Written & (1u << (V.Offset / 8))) && V != Source)
        return false;
    if (Second && !(Written & (1u << 1)) &&
        Op.Output == NdVar::reg(a64reg::X0, 8))
      Checked = checkedRecordTarget(Kernel, Entry, Op);
    if (Op.Output.isReg() && Op.Output.Offset <= a64reg::X8)
      Written |= 1u << (Op.Output.Offset / 8);
  }
  if (Second) {
    if (Checked == InvalidVA || Image.functionHasBytePatch(Checked))
      return false;
  } else if (!validatesAndReleasesDevice(Image, Body))
    return false;
  Hint.ReturnType = NdType::makeVoid();
  Hint.Parameters = {{"arg0", NdType::makePtr()}};
  if (Second)
    Hint.Parameters.push_back({"arg1", NdType::makePtr()});
  return true;
}

va_t KernelCallEvidence::recordWriterTarget(
    const KernelReceiver &Candidate) const {
  if (!Index || Candidate.Mode != KernelReceiver::Kind::ResultStorage ||
      Candidate.Body->Blocks.size() != 1)
    return InvalidVA;
  for (const auto &Op : llvm::reverse(Candidate.Body->Blocks.front().Ops)) {
    if (Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Opcode == NdOp::CALL)
      return Op.NumInputs && Op.Inputs[0].isConst() ? Op.Inputs[0].Offset
                                                    : InvalidVA;
  }
  return InvalidVA;
}

void KernelCallEvidence::visitReceiverSignatures(
    const BinaryImage &Image, llvm::ArrayRef<KernelReceiver> Entries,
    llvm::ArrayRef<va_t> NullaryCalls, AArch64BTFEvidence &Evidence,
    llvm::function_ref<bool(va_t)> IsBound,
    llvm::function_ref<void(va_t, SourceFunctionTypeHint)> Publish) const {
  const auto Eligible = [&](const KernelReceiver &R) {
    return Index || (NoTable && Image.AArch64LinuxKernel->Android12 &&
                     R.Mode == KernelReceiver::Kind::RecordCleanup && !R.Field);
  };
  if (Entries.empty() || (!Index && llvm::none_of(Entries, Eligible)))
    return;
  // A BTF FUNC has a name but no PC. Reject folded aliases and homonyms,
  // and never authenticate a synthesized name. Keep only candidate keys.
  struct CandidateName {
    llvm::StringRef Text;
    bool HasExtent = false;
  };
  llvm::DenseMap<va_t, CandidateName> Names;
  for (const auto &Candidate : Entries)
    if (Eligible(Candidate))
      Names.try_emplace(Candidate.Entry);
  const auto VisitNames = [&](auto Visit) {
    for (const auto &S : Image.Symbols)
      if (S.IsFunc && !S.IsBoundaryGuess && S.Origin == NameOrigin::Stated &&
          !S.Name.empty())
        Visit(S.Addr, S.Name, S.Size != 0);
    for (const auto &E : Image.Exports)
      if (!E.Name.empty())
        Visit(E.Addr, E.Name, false);
  };
  VisitNames([&](va_t Entry, llvm::StringRef Name, bool HasExtent) {
    if (auto It = Names.find(Entry); It != Names.end()) {
      auto &Known = It->second;
      if (Known.Text.empty() || Known.Text == Name) {
        Known.Text = Name;
        Known.HasExtent |= HasExtent;
      } else
        Names.erase(It);
    }
  });
  const auto &Roles = Image.AArch64LinuxKernel->RoutineABIs;
  struct Definition {
    va_t Entry;
    std::optional<SourceFunctionTypeHint> Signature;
    AArch64BTFEvidence::LoadSites Loads;
    llvm::SmallVector<va_t, 2> RequireUnary;
    bool WideResult = false;
  };
  llvm::DenseMap<llvm::StringRef, Definition> Matches;
  llvm::SmallDenseSet<va_t, 8> CleanupCalls;
  std::map<va_t, std::string> Labels;
  for (const auto &Candidate : Entries) {
    const auto &[Entry, Body, Mode, WrittenBytes, Field] = Candidate;
    if (!Eligible(Candidate))
      continue;
    const auto Binding = Names.find(Entry);
    if (Binding == Names.end())
      continue;
    const bool Storage = Mode == KernelReceiver::Kind::ResultStorage;
    auto &Name = Binding->second.Text;
    if (Name.empty() && Body && !Image.isELF() && !Image.findSymbolAt(Entry) &&
        (Storage || hasSignedExits(*Body))) {
      auto Label = linux_arm64::boundedTextLabel(
          *Image.AArch64LinuxKernel, Entry, Body->computedSize(),
          /*AllowLocal=*/Storage ||
              Mode == KernelReceiver::Kind::RecordCleanup);
      if (!Label.empty())
        Name = Labels.emplace(Entry, std::move(Label)).first->second;
    }
    if (Name.empty())
      continue;
    SourceCallTypeHint Call;
    Definition Match{Entry, std::nullopt, {}, {}};
    if (Storage) {
      if (types::btfWideRecordResult(*Index, Name)) {
        Match.WideResult = true;
        Matches.try_emplace(Name, std::move(Match));
      }
      continue;
    }
    bool Bind = true;
    if (!Index) {
      if (!android12ListCleanup(Image, Name, *Body, Call.Signature))
        continue;
    } else if (const auto It = Roles.find(Entry); It != Roles.end()) {
      if (!tableSignature(*Index, Name, It->second, Call.Signature))
        continue;
    } else if (Mode == KernelReceiver::Kind::RecordWriter) {
      using Kind = types::BTFScalarParameter::Kind;
      const auto Args = types::btfVoidParameters(*Index, Name, 2);
      if (!Args || Args->size() != 2 || Args->front().Type == Kind::Pointer ||
          Args->front().Bytes != 8 ||
          Args->back().WritableStructBytes != WrittenBytes)
        continue;
      Call.Signature.ReturnType = NdType::makeVoid();
      Call.Signature.Parameters = {{"arg0", scalarType(Args->front())},
                                   {"arg1", NdType::makePtr()}};
    } else if (Mode == KernelReceiver::Kind::X0Forwarder) {
      const auto Decl = types::btfUnaryScalarDefinition(*Index, Name);
      if (!Decl || Decl->Argument.Bytes != 8 || Decl->Result.Bytes != 8)
        continue;
      Call.Signature.ReturnType = scalarType(Decl->Result);
      Call.Signature.Parameters = {{"arg0", scalarType(Decl->Argument)}};
    } else if (Body) {
      const auto Args = types::btfVoidParameters(*Index, Name, 8);
      // Only a complete scalar list with one GPR per argument establishes
      // the correspondence. A 128-bit integer can skip or occupy two slots.
      if (!Args ||
          llvm::any_of(*Args, [](const auto &P) { return P.Bytes > 8; }))
        continue;
      if (llvm::any_of(*Args,
                       [](const auto &P) { return P.VolatilePointeeBytes; })) {
        const auto Observe = [&](unsigned Slot, uint64_t Offset,
                                 const LowOp &Op) {
          if (Slot >= Args->size())
            return false;
          const auto Size = (*Args)[Slot].VolatilePointeeBytes;
          if (Offset < Size && Op.Output.Size <= Size - Offset &&
              preservesTrackingInputs(Image, Entry, Op.Addr + 4))
            Match.Loads.emplace(Op.Addr, Op.Seq);
          return false; // keep looking for repeated observations
        };
        inputLoad(*Body, Observe);
      }
      Bind = Mode == KernelReceiver::Kind::Signature ||
             Mode == KernelReceiver::Kind::RecordCleanup;
      // Discovery can publish a name from a landing pad alone. Without
      // an extent it is still a label, not proof that the caller owns
      // both arms of the join. Keep independent load evidence above.
      const auto &Kernel = *Image.AArch64LinuxKernel;
      if (Bind && !Image.isELF() && !Binding->second.HasExtent &&
          Kernel.hasEmbeddedFunctionStart(Entry))
        Bind = hasSignedExits(*Body) &&
               linux_arm64::boundedTextLabel(
                   Kernel, Entry, Body->computedSize(),
                   /*AllowLocal=*/Mode ==
                       KernelReceiver::Kind::RecordCleanup) == Name;
      if (Bind)
        Bind = joinedVoidSignature(*Args, Candidate, NullaryCalls,
                                   Match.RequireUnary, Call.Signature);
    } else {
      const auto Decl = types::btfReceiverDefinition(*Index, Name, {}, 1);
      if (!Decl || Decl->Widths.front() != 8 || Decl->ResultBytes)
        continue;
      Call.Signature.ReturnType = NdType::makeVoid();
      Call.Signature.Parameters = {{"arg0", NdType::makePtr()}};
    }
    std::string Error;
    if (Bind &&
        assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error))
      Match.Signature = std::move(Call.Signature);
    if (Index && Match.Signature && Mode == KernelReceiver::Kind::RecordCleanup)
      for (const auto &Block : Body->Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
            CleanupCalls.insert(Op.Inputs[0].Offset);
    if (Match.Signature || !Match.Loads.empty())
      Matches.try_emplace(Name, std::move(Match));
  }
  if (Matches.empty())
    return;
  // A direct BL proves the destination, not its argument count. Require
  // the unique named BTF definition there, including for a local function
  // not displayed as a public symbol. Check all spellings in the same
  // stream as the enclosing definitions, without publishing a new root.
  const auto TargetName = [&](va_t Target) -> llvm::StringRef {
    if (Image.functionHasBytePatch(Target) || !Image.isCodeRange(Target, 4))
      return {};
    if (auto Name = Names.lookup(Target).Text; !Name.empty())
      return Name;
    if (const auto *S = Image.findSymbolAt(Target);
        S && S->IsFunc && !S->IsBoundaryGuess &&
        S->Origin == NameOrigin::Stated)
      return S->Name;
    if (Image.isELF())
      return {};
    auto Label = linux_arm64::boundedTextLabel(*Image.AArch64LinuxKernel,
                                               Target, 4, /*AllowLocal=*/true);
    return Labels.emplace(Target, std::move(Label)).first->second;
  };
  // A list update can leave either a field address or a validation flag
  // in X0 before notifying an observer. Neither is an argument if this
  // build defines the observer as void(void). Apply the same uniqueness
  // check as for the owner, even if the observer itself was not selected.
  for (va_t Target : CleanupCalls) {
    if (IsBound(Target))
      continue;
    const auto Name = TargetName(Target);
    if (Name.empty() || !types::btfVoidParameters(*Index, Name, 0))
      continue;
    SourceCallTypeHint Call;
    Call.Signature.ReturnType = NdType::makeVoid();
    std::string Error;
    if (assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error)) {
      Names[Target].Text = Name;
      Matches.try_emplace(
          Name, Definition{Target, std::move(Call.Signature), {}, {}});
    }
  }
  llvm::DenseMap<llvm::StringRef, va_t> Unary;
  for (const auto &[_, Match] : Matches) {
    if (!Match.Signature)
      continue;
    for (va_t Target : Match.RequireUnary) {
      const auto Name = TargetName(Target);
      if (Name.empty() || !types::btfReceiverDefinition(*Index, Name, {}, 1))
        continue;
      Names[Target].Text = Name;
      Unary.try_emplace(Name, Target);
    }
  }
  const auto RejectAlias = [&](va_t Entry, llvm::StringRef Name) {
    if (auto It = Matches.find(Name);
        It != Matches.end() && It->second.Entry != Entry)
      Matches.erase(It);
    if (auto It = Unary.find(Name); It != Unary.end() && It->second != Entry)
      Unary.erase(It);
    if (auto Owner = Names.lookup(Entry).Text;
        !Owner.empty() && Owner != Name) {
      Matches.erase(Owner);
      Unary.erase(Owner);
    }
  };
  VisitNames([&](va_t Entry, llvm::StringRef Name, bool) {
    RejectAlias(Entry, Name);
  });
  // Check every spelling for aliases and homonyms, including those not
  // displayed by the loader. Stream the table only once per selection.
  linux_arm64::visitTextLabels(*Image.AArch64LinuxKernel, RejectAlias);
  for (auto &[Name, Match] : Matches) {
    if (Match.WideResult)
      Evidence.WideRecordResults.insert(Match.Entry);
    if (!Match.Loads.empty())
      Evidence.ObservedLoads.emplace(Match.Entry, std::move(Match.Loads));
    if (Match.Signature && llvm::all_of(Match.RequireUnary, [&](va_t Target) {
          auto It = Unary.find(Names.lookup(Target).Text);
          return It != Unary.end() && It->second == Target;
        })) {
      Evidence.CallTargets.insert(Match.Entry);
      Publish(Match.Entry, std::move(*Match.Signature));
    }
  }
}

// The older v4 routine preserves its incoming W1 across a call. Its first
// local step reads the register, rather than just forwarding stale state.
static bool readsSecondWord(const BinaryImage &Image, const LowFunc &F) {
  if (F.AnalysisOnly || F.Blocks.empty() ||
      F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(F)))
    return false;
  const auto Effect = localRegisterEffect(Image, F);
  return !Effect.Incomplete && !Effect.UnknownEntryReads &&
         !Effect.UnknownObservers && !Effect.Blocks.empty() &&
         !Effect.Blocks.front().Steps.empty() &&
         Effect.Blocks.front().Steps.front().Reads[1] == 4;
}

// A backport can add the blocking flag to the dispatcher and not to v4,
// or vice versa. Check the actual definition in this image independently
// at each call boundary. Assign carriers only after the full type is known.
std::optional<SourceFunctionTypeHint>
KernelCallEvidence::signature(const BinaryImage &Image, const LowFunc &Body,
                              AArch64LinuxRoutineABI ABI) const {
  const auto Name = Image.statedFunctionNameAt(Body.Entry);
  if (Name.empty() ||
      llvm::any_of(Image.AArch64LinuxKernel->RoutineABIs, [&](const auto &It) {
        return It.first != Body.Entry && It.second == ABI &&
               Image.statedFunctionNameAt(It.first) == Name;
      }))
    return std::nullopt;
  using Role = AArch64LinuxRoutineABI;
  const bool Block = ABI == Role::KVMVCPUBlock;
  const bool V4 = ABI == Role::KVMVGICv4Put;
  unsigned ResultBytes = V4 ? 4 : 0;
  bool Flag = false;
  if (Index) {
    const auto Decl =
        types::btfReceiverDefinition(*Index, Name, "kvm_vcpu", Block ? 1 : 2);
    if (!Decl || Decl->Widths.front() != 8 ||
        (Block ? Decl->ResultBytes > 1 : Decl->ResultBytes != ResultBytes) ||
        (Decl->Widths.size() == 2 && Decl->Widths[1] != 1))
      return std::nullopt;
    ResultBytes = Decl->ResultBytes;
    Flag = Decl->Widths.size() == 2;
  } else if (!NoTable || Block) {
    return std::nullopt;
  } else if (V4) {
    if (!readsSecondWord(Image, Body))
      return std::nullopt;
    Flag = true;
  } else if (PutInputs.size() != 2 ||
             (!PutInputs.contains(Body.Entry) &&
              (Name != "kvm_vgic_put" || Body.AnalysisOnly ||
               !lowBlocksShowEveryEntry(CallRegisterBodyView(Body)) ||
               !(unreadAArch64VoidArguments(Image, Body, &PutInputs) & 2)))) {
    return std::nullopt;
  }
  SourceCallTypeHint Call;
  auto &Hint = Call.Signature;
  Hint.ReturnType =
      ResultBytes ? NdType::makeInt(ResultBytes, V4) : NdType::makeVoid();
  Hint.Parameters = {
      {"vcpu", NdType::makePtr(NdType::makeNamedRecord("kvm_vcpu"))}};
  if (Flag)
    Hint.Parameters.push_back(
        {V4 ? "need_db" : "blocking", NdType::makeInt(1, false)});
  std::string Error;
  if (!assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error))
    return std::nullopt;
  return std::move(Hint);
}

} // namespace neverd::pipeline_detail
