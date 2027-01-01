//===- CFGBuilderScalarBranch.cpp - Exact scalar control transfers --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recovers constant and finite scalar targets before tail-call conversion.
/// Unknown live-ins, mutable loads and partial writes never invent facts.

#include "AArch64/CarryDispatch.h"
#include "ARM/ARMIndexedTransfer.h"
#include "LowScalarExpression.h"
#include "LowScalarTargets.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/ARMInterworking.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/ARM/IndexedDispatch.h"
#include "neverd/loader/ELF/SPUCode.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
namespace {
// Registered C++ resumptions may add roots after scalar recovery. Neither
// numeric proof can certify a finite cover before that closure is complete.
bool hasDeferredScalarRoots(const LowFunc &Func, Arch Architecture) {
  return Architecture == Arch::X86 && Func.ExceptionMetadata &&
         Func.ExceptionMetadata->Registration && Func.ExceptionMetadata->Cxx;
}
} // namespace

bool CFGBuilder::recoverComputedScalarBranches(const BinaryImage &Img,
                                               Decoder &Dec, LowFunc &Func,
                                               size_t &RemainingWork) {
  const bool ARM = supportsARMIndexedDispatch(Img);
  if ((!ARM && Img.Arch != Arch::X86 && Img.Arch != Arch::X64) ||
      hasDeferredScalarRoots(Func, Img.Arch))
    return false;
  auto Applicable = [ARM](const InsnRecord &R) {
    return ARM ? R.Mode == InstructionMode::ARM && R.IsInstructionGuard &&
                     R.IsCond && R.Size == arm::kInsnSize &&
                     R.BranchTarget == R.Addr + arm::kInsnSize
               : !R.IsCond;
  };
  if (std::none_of(Insns.begin(), Insns.end(), [&](const auto &Entry) {
        const auto &R = Entry.second;
        return R.ComputedScalarTargets ||
               (R.IsBranch && R.IsIndirect && !R.IsCall && Applicable(R) &&
                !R.IsRet && !R.RejectedComputedTargets &&
                !R.RejectedScalarBranch && !R.ScalarBranchInput &&
                R.JumpTableTargets.empty());
      }))
    return false;
  // Only an edge through the immediately preceding comparison can read
  // its flags. Recheck the block boundary on every round as new entries
  // can revoke that proof.
  auto Indexed = [&](const InsnRecord &Rec) -> std::vector<va_t> {
    const va_t At = Rec.Addr;
    if (At < arm::kInsnSize || BlockStarts.count(At) || At == Func.Entry ||
        PersistentCFGRoots.count(At) || RelocationCFGRootSources.count(At))
      return {};
    const va_t Before = At - arm::kInsnSize;
    const auto It = Insns.find(Before);
    if (It == Insns.end() || It->second.Mode != InstructionMode::ARM ||
        It->second.Size != arm::kInsnSize || It->second.IsBranch ||
        It->second.IsCall || It->second.IsInstructionGuard)
      return {};
    const auto *Bytes = Img.readVA(Before, 2 * arm::kInsnSize);
    DecodedInsn Inst;
    if (!Bytes || !Dec.selectMode(Img, Before, InstructionMode::ARM) ||
        Dec.decodeOne(Bytes, arm::kInsnSize, Before, Inst) != arm::kInsnSize ||
        !Inst.Raw)
      return {};
    const auto Guard = armIndexGuard(*Inst.Raw);
    if (!Guard ||
        Dec.decodeOne(Bytes + arm::kInsnSize, arm::kInsnSize, At, Inst) !=
            arm::kInsnSize ||
        !Inst.Raw)
      return {};
    const LowOp *Shift = detail::armIndexShift(Rec.Ops);
    if (!Shift || Shift->Addr != At)
      return {};
    const auto Index = mapCapstoneReg(static_cast<arm_reg>(Guard->Register));
    if (Index.Offset != Shift->Inputs[0].Offset ||
        Index.Size != Shift->Inputs[0].Size)
      return {};
    if (Guard->Count > RemainingWork) {
      RemainingWork = 0;
      return {};
    }
    RemainingWork -= Guard->Count;
    // Keep one entry per index. CFG construction coalesces shared edges.
    return armIndexedTargets(Img, *Guard, *Inst.Raw);
  };
  const auto Targets =
      ARM ? std::nullopt : finiteScalarBranchTargets(Func, RemainingWork);
  bool Changed = false;
  std::vector<va_t> Explore;
  for (auto &[Address, Rec] : Insns) {
    if (!Rec.IsBranch || !Rec.IsIndirect || Rec.IsCall || !Applicable(Rec) ||
        Rec.IsRet || Rec.RejectedComputedTargets || Rec.RejectedScalarBranch ||
        Rec.ScalarBranchInput ||
        (!Rec.ComputedScalarTargets && !Rec.JumpTableTargets.empty()))
      continue;
    std::vector<va_t> Values;
    if (ARM)
      Values = Indexed(Rec);
    else if (Targets)
      if (const auto Found = Targets->find(Address); Found != Targets->end())
        Values = Found->second;
    // A singleton scalar belongs to exact-branch recovery. A guarded
    // table can have multiple indices even when they share a label.
    const bool Valid =
        Values.size() > 1 &&
        std::all_of(Values.begin(), Values.end(), [&](va_t T) {
          // A case that saves LR for a nested call can resemble an
          // entry. A symbol or an independently known callee still wins.
          return T != InvalidVA &&
                 !isTailCallTarget(T, /*IncludeBoundaryGuesses=*/!ARM) &&
                 Img.hasExecutableCodeOwnerRange(T, getInsnAlignment()) &&
                 Img.readVA(T, getInsnAlignment());
        });
    if (!Valid) {
      if (Rec.ComputedScalarTargets) {
        Rec.JumpTableTargets.clear();
        Rec.ComputedScalarTargets = false;
        Rec.RejectedComputedTargets = true;
        Changed = true;
      }
      continue;
    }
    if (Rec.ComputedScalarTargets && Rec.JumpTableTargets == Values)
      continue;
    Rec.ComputedScalarTargets = true;
    Rec.JumpTableTargets = Values;
    ResolvedTableInfo.erase(Address);
    for (va_t Target : Values) {
      BlockStarts.insert(Target);
      Explore.push_back(Target);
    }
    Changed = true;
  }
  if (Changed) {
    for (va_t Target : Explore)
      if (!ExploredAddrs.count(Target))
        explore(Img, Dec, Target);
    exploreAddressTakenRoots(Img, Dec);
    splitBlocks();
    rebuildBlocks(Func);
  }
  return Changed;
}

bool CFGBuilder::recoverScalarConstantBranches(const BinaryImage &Img,
                                               Decoder &Dec, LowFunc &Func,
                                               size_t &RemainingWork,
                                               ScalarImageFacts &ImageScalars) {
  // A guarded PPC transfer retains its physical CTR operand and fallthrough.
  // Its proven taken destinations belong to that transfer alone.
  const bool PPC = isPowerPC(Img.Arch);
  const bool SPU = Img.Arch == Arch::SPU && Img.isELF() && !Img.IsRelocatable;
  const bool GBA = Img.Arch == Arch::ARM && Img.ARMGameBoyAdvance &&
                   Img.Format == BinaryFormat::Raw &&
                   Img.ARMReachabilityConstrained &&
                   !Img.ARMVeneerTargets.empty();
  if (!PPC && !SPU && !GBA && Img.Arch != Arch::X86 && Img.Arch != Arch::X64 &&
      Img.Arch != Arch::AArch64)
    return false;
  const auto Candidate = [PPC, SPU, GBA, &Img](const InsnRecord &Rec) {
    if (GBA) {
      if (Rec.ScalarBranchInput)
        return true;
      if (Rec.Mode != InstructionMode::ARM || Rec.Size != arm::kInsnSize ||
          !Rec.IsBranch || !Rec.IsIndirect || Rec.IsCall || Rec.IsRet ||
          (Rec.IsCond &&
           (!Rec.IsInstructionGuard || !armExchangeCondition(Rec.Ops))) ||
          Rec.IsTableBranch || Rec.RejectedScalarBranch ||
          Rec.RejectedComputedTargets || !Rec.JumpTableTargets.empty() ||
          Img.hasBytePatchIn(Rec.Addr, Rec.Size))
        return false;
      const auto *Bytes = Img.readVA(Rec.Addr, Rec.Size);
      if (!Bytes)
        return false;
      const uint32_t Word = readLE<uint32_t>(Bytes);
      const auto Condition = branch::ArmCondition.extract(Word);
      return branch::ArmBranchExchangeAnyCondition.matches(Word) &&
             Condition != branch::ArmConditionUnconditional &&
             Rec.IsCond == (Condition != branch::ArmConditionAlways);
    }
    // Guarded SPU branches jump to the next PC on the untaken edge.
    // BISLED may also write the link before testing the event.
    const bool Applicable =
        SPU   ? !Rec.IsCond || Rec.BranchTarget == spu::nextPC(Rec.Addr)
        : PPC ? Rec.IsCond && Rec.IsInstructionGuard
              : !Rec.IsCond;
    return Rec.ScalarBranchInput ||
           (Rec.IsBranch && Rec.IsIndirect && !Rec.IsCall && !Rec.IsRet &&
            Applicable && !Rec.RejectedScalarBranch &&
            !Rec.RejectedComputedTargets && Rec.JumpTableTargets.empty());
  };
  if (std::none_of(Insns.begin(), Insns.end(),
                   [&](const auto &Entry) { return Candidate(Entry.second); }))
    return false;

  bool Changed = false;
  // For the SPU follow only an exact register value. Local storage can
  // change independently of scalar instructions, even for ELF code.
  const bool AllowFinite =
      !SPU && !GBA && !hasDeferredScalarRoots(Func, Img.Arch);
  // All image metadata is fixed throughout discovery. Cache failures as well
  // as successes so repeated instructions/rounds do not rescan the image.
  auto Spend = [&](size_t Work) {
    if (Work > RemainingWork) {
      RemainingWork = 0;
      return false;
    }
    RemainingWork -= Work;
    return true;
  };
  // Numeric and symbolic walks borrow only the same authenticated image
  // bytes. The cache is scoped to this unchanged-image CFG construction. The
  // walk only follows values to the code they name, so an image that runs at
  // its link address also yields the addresses it stores (a Go table read
  // with a constant index).
  auto ReadImage = [&](const LowOp &Op,
                       uint64_t Address) -> std::optional<uint64_t> {
    // The image's own headers describe the image that runs, not this file:
    // a read of them stays a read (BinaryImage::imageBaseOffset).
    if (SPU || Op.Opcode != NdOp::LOAD || Op.NumInputs != 1 ||
        !Op.Output.Size || Op.Output.Size > sizeof(uint64_t) ||
        Op.Inputs[0].Size < Img.getPointerSize() ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Img.imageBaseOffset(Address))
      return {};
    // Raw cartridge images have no object-file relocation records. Only
    // read a complete immutable bus word. Rotation, if any, is in the IR.
    if (GBA) {
      if (Op.Output.Size != sizeof(uint32_t) || Address % sizeof(uint32_t) ||
          Img.hasBytePatchIn(Address, sizeof(uint32_t)) ||
          !Img.readOnlyAfterRelocations(Address, sizeof(uint32_t)))
        return {};
      const auto *Bytes = Img.readVA(Address, sizeof(uint32_t));
      if (!Bytes)
        return {};
      return readLE<uint32_t>(Bytes);
    }
    const auto Key = std::make_pair(Address, Op.Output.Size);
    auto [It, Inserted] = ImageScalars.try_emplace(Key);
    if (Inserted)
      It->second = readImmutableBranchScalar(Img, Address, Op.Output.Size,
                                             &RemainingWork);
    return It->second;
  };
  auto Restore = [&](InsnRecord &Rec) {
    if (!Rec.ScalarBranchInput)
      return false;
    if (Rec.IsIndirect) {
      Rec.JumpTableTargets.clear();
      Rec.ScalarBranchInput.reset();
      Rec.RejectedScalarBranch = true;
      return true;
    }
    for (LowOp &Op : Rec.Ops)
      if (Op.Opcode == NdOp::BRANCH && Op.NumInputs == 1) {
        Op.Opcode = NdOp::INDIR_BR;
        Op.Inputs[0] = *Rec.ScalarBranchInput;
        Rec.IsIndirect = true;
        Rec.BranchTarget = InvalidVA;
        Rec.Immediate.reset();
        Rec.ScalarBranchInput.reset();
        Rec.RejectedScalarBranch = true;
        return true;
      }
    return false;
  };

  using ScalarTargets = std::optional<std::vector<uint64_t>>;
  for (;;) {
    std::map<va_t, ScalarTargets> Targets;
    bool Complete = true;
    for (const LowBlock &Block : Func.Blocks) {
      if (!Spend(1)) {
        Complete = false;
        break;
      }
      if (Block.InstructionBoundaries.empty())
        continue;
      const auto Last = Insns.find(Block.InstructionBoundaries.back().Address);
      if (Last == Insns.end()) {
        Complete = false;
        break;
      }
      const auto &Terminator = Last->second;
      if (!Candidate(Terminator))
        continue;
      // Direct edges transport register state without a new ABI invocation.
      // Recovered edges cannot justify their own proof. Independent roots and
      // exceptional entries retain arbitrary incoming state.
      struct ScalarPath {
        llvm::SmallVector<const LowBlock *, 8> Blocks;
        llvm::SmallDenseSet<int, 8> Seen;
        llvm::SmallPtrSet<const InsnRecord *, 8> DirectEdges;
      };
      const auto Independent = [&](const LowBlock &Current) {
        return Current.StartAddr == Func.Entry ||
               !Current.ExceptionalPreds.empty() ||
               Func.ModuleAnalysisRoots.count(Current.StartAddr) ||
               Func.OrdinaryModuleAnalysisRoots.count(Current.StartAddr);
      };
      const auto AppendPredecessor = [&](ScalarPath &Path, int P) {
        if (!Spend(1)) {
          Complete = false;
          return false;
        }
        const LowBlock &Current = *Path.Blocks.back();
        if (P < 0 || static_cast<size_t>(P) >= Func.Blocks.size() ||
            Path.Seen.contains(P))
          return false;
        const LowBlock &Previous = Func.Blocks[P];
        if (Previous.InstructionBoundaries.empty())
          return false;
        const auto Edge =
            Insns.find(Previous.InstructionBoundaries.back().Address);
        if (Edge == Insns.end())
          return false;
        const InsnRecord &Transfer = Edge->second;
        if (Transfer.IsCall || Transfer.IsRet || Transfer.IsIndirect ||
            Transfer.ScalarBranchInput || Transfer.IsOpaqueTerminator ||
            Transfer.IsInstructionGuard ||
            (Transfer.IsBranch && Transfer.BranchTarget != Current.StartAddr &&
             (!Transfer.IsCond || Previous.EndAddr != Current.StartAddr)) ||
            (!Transfer.IsBranch && Previous.EndAddr != Current.StartAddr))
          return false;
        Path.Seen.insert(P);
        Path.DirectEdges.insert(&Transfer);
        Path.Blocks.push_back(&Previous);
        return true;
      };
      const auto ExtendPath = [&](ScalarPath &Path) {
        while (Complete) {
          const LowBlock &Current = *Path.Blocks.back();
          if (!Spend(1)) {
            Complete = false;
            break;
          }
          if (Independent(Current) || Current.Preds.size() != 1 ||
              !AppendPredecessor(Path, Current.Preds.front()))
            break;
        }
      };
      const auto EvaluatePath = [&](const ScalarPath &Path) -> ScalarTargets {
        // A cartridge tail transfer must still return to the incoming LR.
        // A local constant cannot rule out a link written on an earlier
        // block. Linked BX calls have their own, stricter recognition.
        if (GBA && Path.Blocks.back()->StartAddr != Func.Entry)
          return {};
        llvm::SmallVector<const InsnRecord *, 16> Instructions;
        for (auto It = Path.Blocks.rbegin(); It != Path.Blocks.rend(); ++It) {
          for (const LowInstructionBoundary &Boundary :
               (*It)->InstructionBoundaries) {
            if (!Spend(1)) {
              Complete = false;
              break;
            }
            const auto At = Insns.find(Boundary.Address);
            if (At == Insns.end()) {
              Complete = false;
              break;
            }
            Instructions.push_back(&At->second);
          }
          if (!Complete)
            break;
        }
        if (!Complete)
          return {};
        // A carry-bounded AArch64 dispatch depends on two actual edges:
        // B.HS to the fragment and CBZ falling through to the computed BR.
        // Require both exact instruction ranges in this predecessor path;
        // neither the layout nor the presence of BTI slots proves reachability.
        if (AllowFinite && Img.Arch == Arch::AArch64 &&
            Img.AArch64LinuxKernel && Path.Blocks.size() >= 3) {
          if (const auto D = aarch64::carryDispatch(Img, Terminator.Addr)) {
            if (!Spend((D->Anchor + 4 - D->Detached + (D->Join - D->Begin)) /
                       4)) {
              Complete = false;
              return {};
            }
            auto It = Instructions.rbegin();
            const auto consume = [&](va_t Begin, va_t End) {
              for (va_t PC = End; PC > Begin; PC -= 4) {
                if (It == Instructions.rend() || (*It)->Addr != PC - 4 ||
                    (*It)->Size != 4 || (*It)->IsInstructionGuard ||
                    (*It)->IsOpaqueTerminator)
                  return false;
                ++It;
              }
              return true;
            };
            if (consume(D->Detached, Terminator.Addr + 4) &&
                consume(D->Begin, D->Join)) {
              // Carry excludes Count itself; CBZ excludes zero. The first
              // BTI and final join are not possible indirect targets.
              const va_t First = Terminator.Addr + 4 + D->Stride;
              std::vector<uint64_t> Values;
              Values.reserve((D->Anchor - First) / D->Stride);
              for (va_t PC = First; PC < D->Anchor; PC += D->Stride)
                Values.push_back(PC);
              return Values;
            }
          }
        }
        std::optional<uint64_t> Target;
        ScalarTargets FiniteTargets;
        // Byte facts preserve architectural subregister overlap exactly. Temps
        // have identities, not byte offsets, and live for one instruction only.
        std::map<uint64_t, uint8_t> Registers;
        std::map<uint64_t, std::pair<uint16_t, uint64_t>> Temps;
        auto ValueOf = [&](const NdVar &Value) -> std::optional<uint64_t> {
          if (!Spend(1 + Value.Size) || !Value.Size || Value.Size > 8)
            return std::nullopt;
          if (Value.isConst())
            return Value.Offset & (UINT64_MAX >> ((8 - Value.Size) * 8));
          if (Value.isTemp()) {
            const auto At = Temps.find(Value.Offset);
            return At != Temps.end() && At->second.first == Value.Size
                       ? std::optional<uint64_t>{At->second.second}
                       : std::nullopt;
          }
          if (!Value.isReg() || Value.Offset > UINT64_MAX - Value.Size)
            return std::nullopt;
          uint64_t Result = 0;
          for (uint16_t I = 0; I < Value.Size; ++I) {
            const auto At = Registers.find(Value.Offset + I);
            if (At == Registers.end())
              return std::nullopt;
            Result |= uint64_t{At->second} << (I * 8);
          }
          return Result;
        };
        for (const InsnRecord *Instruction : Instructions) {
          if (!Spend(1 + Temps.size())) {
            Complete = false;
            break;
          }
          Temps.clear();
          const InsnRecord &Rec = *Instruction;
          for (const LowOp &Op : Rec.Ops) {
            if (!Spend(1)) {
              Complete = false;
              break;
            }
            if (Instruction == &Terminator && Op.NumInputs == 1 &&
                (Op.Opcode == NdOp::INDIR_BR ||
                 (Op.Opcode == NdOp::BRANCH && Rec.ScalarBranchInput))) {
              Target = ValueOf(Rec.ScalarBranchInput.value_or(Op.Inputs[0]));
            }
            if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
                (GBA && Op.Opcode == NdOp::INTRINSIC)) {
              if (!Spend(Registers.size() + Temps.size())) {
                Complete = false;
                break;
              }
              Registers.clear();
              Temps.clear();
            }
            const NdVar &Output = Op.Output;
            if (GBA && Output.isReg() && Output.Offset == armreg::LR)
              return {};
            if (!Output.isReg() && !Output.isTemp())
              continue;
            auto Result = lowScalarConstantResult(Op, ValueOf);
            if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1)
              if (auto Address = ValueOf(Op.Inputs[0]))
                Result = ReadImage(Op, *Address);
            if (!Spend(1 + Output.Size)) {
              Complete = false;
              break;
            }
            if (Output.isTemp()) {
              if (Result)
                Temps[Output.Offset] = {Output.Size, *Result};
              else
                Temps.erase(Output.Offset);
            } else if (Output.Offset <= UINT64_MAX - Output.Size) {
              for (uint16_t I = 0; I < Output.Size; ++I)
                if (Result)
                  Registers[Output.Offset + I] = uint8_t(*Result >> (I * 8));
                else
                  Registers.erase(Output.Offset + I);
            } else
              Registers.clear();
          }
          if (!Complete)
            break;
          if (Rec.IsOpaqueTerminator || Rec.IsInstructionGuard) {
            if (!Spend(Registers.size() + Temps.size())) {
              Complete = false;
              break;
            }
            Registers.clear();
            Temps.clear();
          }
        }
        if (!Complete || RemainingWork == 0) {
          Complete = false;
          return {};
        }
        if (!Target && !SPU && !GBA) {
          std::vector<LowOp> Operations;
          bool Bounded = true;
          for (const InsnRecord *Instruction : Instructions) {
            for (const LowOp &Op : Instruction->Ops) {
              if (Op.Addr == Terminator.Addr && Op.NumInputs == 1 &&
                  (Op.Opcode == NdOp::INDIR_BR ||
                   (Op.Opcode == NdOp::BRANCH &&
                    Terminator.ScalarBranchInput))) {
                symbolic::SymContext Ctx;
                const auto Expr = symbolicScalarExpression(
                    Ctx, Operations,
                    Terminator.ScalarBranchInput.value_or(Op.Inputs[0]),
                    Terminator.Addr, RemainingWork, ReadImage);
                Target = constantScalarExpression(Ctx, Expr, RemainingWork);
                if (!Target && AllowFinite)
                  FiniteTargets =
                      finiteScalarExpression(Ctx, Expr, RemainingWork);
                Bounded = false;
                break;
              }
              // Prefix edges contribute no path predicate. Every value must
              // hold for arbitrary input on this straight sequence.
              if (Path.DirectEdges.contains(Instruction) &&
                  (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR))
                continue;
              // Reaching the indirect transfer means its own instruction
              // guard fell through. Keep the selector independent of the
              // predicate and leave every earlier control boundary intact.
              if (Instruction == &Terminator && Terminator.IsInstructionGuard &&
                  Op.Opcode == NdOp::COND_BR)
                continue;
              if (Operations.size() ==
                  limits::kMaxScalarBranchSymbolicOperations) {
                Bounded = false;
                break;
              }
              Operations.push_back(Op);
            }
            if (!Bounded)
              break;
          }
        }
        return Target ? ScalarTargets{std::vector<uint64_t>{*Target}}
                      : FiniteTargets;
      };
      ScalarPath Path;
      Path.Blocks.push_back(&Block);
      Path.Seen.insert(Block.Id);
      // Prefer a target proved independent of the block's incoming state.
      // Unrelated predecessors must not spend a local proof's work budget.
      auto Target = EvaluatePath(Path);
      if (Complete && !Target) {
        ExtendPath(Path);
        if (Path.Blocks.size() > 1)
          Target = EvaluatePath(Path);
      }
      const LowBlock &Join = *Path.Blocks.back();
      if (Complete && !Target && Join.Preds.size() > 1 && !Independent(Join)) {
        // Every incoming path must supply a complete cover. Union these
        // covers without recursively enumerating earlier joins, whose inputs
        // remain arbitrary. No uncovered edge may borrow another's mask.
        ScalarTargets Common{std::vector<uint64_t>{}};
        for (int P : Join.Preds) {
          ScalarPath Incoming = Path;
          if (!AppendPredecessor(Incoming, P)) {
            Common.reset();
            break;
          }
          ExtendPath(Incoming);
          const auto Value = EvaluatePath(Incoming);
          if (!Complete || !Value) {
            Common.reset();
            break;
          }
          // Prepay sorted-vector insertion, including shifting the existing
          // cover. A failed union cannot publish only its earlier paths.
          if (!Spend(Value->size() * (1 + Common->size() + Value->size()))) {
            Complete = false;
            Common.reset();
            break;
          }
          for (uint64_t Bits : *Value)
            if (!std::binary_search(Common->begin(), Common->end(), Bits))
              Common->insert(
                  std::lower_bound(Common->begin(), Common->end(), Bits), Bits);
          if (Common->size() > limits::kMaxScalarBranchFiniteValues ||
              (!AllowFinite && Common->size() > 1)) {
            Common.reset();
            break;
          }
        }
        Target = Common;
      }
      // Keep the tag in the proof until all predecessor values agree.
      // A code pointer in the other instruction set names a different edge.
      if (GBA && Target && !Target->empty()) {
        const auto Bits = Target->front();
        const auto Mode =
            (Bits & 1u) ? InstructionMode::Thumb : InstructionMode::ARM;
        const auto Address = armExchangeTarget(Img, Bits, Mode);
        if (!Address || !Img.ARMVeneerTargets.count(*Address) ||
            !isKnownFunctionEntry(*Address) || !isTailCallTarget(*Address))
          Target.reset();
        else
          Target->front() = *Address;
      }
      Targets[Terminator.Addr] = Target;
      if (!Complete)
        break;
    }
    if (!Complete) {
      // No prefix of an incomplete proof can retain authority after new edges
      // have been explored. Restoring is bounded by the decoded instruction
      // inventory and cannot start more exploration.
      bool Restored = false;
      for (auto &[Addr, Rec] : Insns)
        Restored |= Restore(Rec);
      if (Restored)
        rebuildBlocks(Func);
      return Changed || Restored;
    }

    bool RoundChanged = false;
    std::vector<va_t> Explore;
    for (const auto &[Addr, Values] : Targets) {
      auto &Rec = Insns.at(Addr);
      // An exact transfer has the same reachability authority as a decoded
      // direct branch. A next-entry bound limits speculative address roots,
      // not discontiguous or backward control flow. explore() still keeps
      // independent function entries as tail calls and checks code ownership
      // for every instruction it reaches.
      const bool Finite = Values && Values->size() > 1;
      const bool Valid =
          Values && !Values->empty() &&
          std::all_of(Values->begin(), Values->end(), [&](uint64_t Target) {
            if (GBA)
              return !Finite &&
                     Img.hasExecutableCodeOwnerAt(Target, ExecutableCodeOwners);
            if (SPU) {
              if (!spu::mappedInstruction(Img, Target))
                return false;
            } else if (Target == InvalidVA ||
                       Target % getInsnAlignment() != 0 ||
                       !Img.hasExecutableCodeOwnerRange(Target,
                                                        getInsnAlignment()) ||
                       !Img.readVA(Target, getInsnAlignment()))
              return false;
            if (!Finite && !Rec.IsCond)
              return true;
            // A finite dispatch is an intra-function CFG, not a set of ABI
            // calls. Do not grant it independent function entries or
            // overlapping decodes.
            if (Target != Func.Entry && isTailCallTarget(Target))
              return false;
            const auto Next = Insns.lower_bound(Target);
            if (Next != Insns.begin()) {
              const auto &Previous = std::prev(Next)->second;
              if (Target - Previous.Addr < Previous.Size)
                return false;
            }
            return true;
          });
      if (Rec.ScalarBranchInput) {
        if (!Valid ||
            (Rec.IsIndirect ? *Values != Rec.JumpTableTargets
                            : Finite || Values->front() != Rec.BranchTarget))
          RoundChanged |= Restore(Rec);
        continue;
      }
      if (!Valid)
        continue;
      for (LowOp &Op : Rec.Ops) {
        if (Op.Opcode != NdOp::INDIR_BR || Op.NumInputs != 1)
          continue;
        Rec.ScalarBranchInput = Op.Inputs[0];
        if (Finite || Rec.IsCond)
          Rec.JumpTableTargets = *Values;
        else {
          Op.Opcode = NdOp::BRANCH;
          Op.Inputs[0] = NdVar::cst(Values->front(), Img.getPointerSize());
          Rec.IsIndirect = false;
          Rec.BranchTarget = Values->front();
          Rec.Immediate = Values->front();
        }
        for (uint64_t Target : *Values) {
          BlockStarts.insert(Target);
          Explore.push_back(Target);
        }
        RoundChanged = true;
        break;
      }
    }
    if (!RoundChanged)
      return Changed;
    Changed = true;
    for (va_t Target : Explore)
      if (!ExploredAddrs.count(Target))
        explore(Img, Dec, Target);
    exploreAddressTakenRoots(Img, Dec);
    splitBlocks();
    rebuildBlocks(Func);
  }
}

} // namespace neverd
