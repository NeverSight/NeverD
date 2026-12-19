//===- X64StackProbeAllocations.cpp - Probed x64 PE allocations ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A probe removed by fresh source conversion still constrains the allocation
/// after its normal return. Keep the fact at that exact subtraction, never at
/// the incoming size: another path or an earlier use may not have probed it.
///
//===----------------------------------------------------------------------===//

#include "X64StackProbeAllocations.h"

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFStackProbe.h"

#include "llvm/Support/Error.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <set>
#include <utility>

namespace neverd::x64_stack_probe {

namespace {

/// Whether \p Op is the x87 state hand-off a function that uses the x87
/// stack makes around a call: an intrinsic of no register output that moves
/// that state between the stack and memory.
bool isX87CallStateTransfer(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs == 0 ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 2 ||
      Op.Inputs[0].Offset >= static_cast<uint64_t>(Intrinsic::_Count) ||
      Op.Output.isReg() || Op.Output.isTemp())
    return false;
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  return Id == Intrinsic::X87ContextExport ||
         Id == Intrinsic::X87ContextRefresh;
}

/// The current subtractions that follow an authenticated probe, with the
/// stack pointer each starts from.
struct ProbedSubtractions {
  std::vector<const MedOp *> Definitions;
  std::vector<MedVar> Bases;
};

ProbedSubtractions probedSubtractions(const MedFunc &Func,
                                      const LowFunc &Source,
                                      const BinaryImage &Image,
                                      size_t &Remaining) {
  if (Image.Arch != Arch::X64 || Image.Format != BinaryFormat::COFF ||
      Func.Entry != Source.Entry || Func.SkippedSSA || Func.AnalystStackFrame)
    return {};
  const auto Charge = [&](size_t Count) {
    if (Count > Remaining) {
      Remaining = 0;
      return false;
    }
    Remaining -= Count;
    return true;
  };
  using Site = std::pair<va_t, int>;
  std::set<Site> Allocations;
  const NdVar SP = NdVar::reg(x86reg::RSP, 8);
  for (const LowBlock &Block : Source.Blocks) {
    if (!Charge(1 + Block.Ops.size() + Block.InstructionBoundaries.size()))
      return {};
    // A guarded block's exceptional edges leave it at a call, so a path that
    // leaves at the probe never reaches the subtraction, and none enters the
    // block between the two. The bound after a normal return still holds.
    if (!Block.ExceptionalPreds.empty())
      continue;
    if (auto Error = validateLowInstructionBoundaries(
            Block, LowInstructionBoundaryRequirement::Required)) {
      llvm::consumeError(std::move(Error));
      continue;
    }
    // The probe preserves every general register, so an allocation may
    // subtract a copy of the size it checked (`mov rax, rcx; call probe;
    // sub rsp, rcx`), even after RAX itself takes a new value. Checked holds
    // the whole registers with the size the last probe checked; Next those
    // with RAX's current value, which the next probe checks.
    std::set<uint64_t> Checked, Next{x86reg::RAX};
    const auto Reset = [&] {
      Checked.clear();
      Next = {x86reg::RAX};
    };
    const auto IsWhole = [](const NdVar &V) {
      return V.isReg() && V.Size == 8 && V.Offset % 8 == 0;
    };
    const auto Overlaps = [](const NdVar &V, uint64_t Register) {
      return V.isReg() && V.Size && V.Offset < Register + 8 &&
             V.Offset + V.Size > Register;
    };
    const auto Forget = [&](std::set<uint64_t> &Registers, const NdVar &V) {
      for (auto It = Registers.begin(); It != Registers.end();)
        It = Overlaps(V, *It) ? Registers.erase(It) : std::next(It);
    };
    for (const auto &Boundary : Block.InstructionBoundaries) {
      if (hasLowInstructionControlFlag(
              Boundary.ControlFlags,
              LowInstructionControlFlag::InstructionGuard)) {
        Reset();
        continue;
      }
      if (Source.ModuleAnalysisRoots.count(Boundary.Address) ||
          (Boundary.Control != LowInstructionControl::None &&
           Boundary.Control != LowInstructionControl::Call))
        Reset();
      for (size_t I = Boundary.FirstOp; I < Boundary.FirstOp + Boundary.OpCount;
           ++I) {
        const LowOp &Op = Block.Ops[I];
        if (Op.Opcode == NdOp::CALL) {
          const auto Probe =
              Boundary.Control == LowInstructionControl::Call && Op.NumInputs &&
                      Op.Inputs[0].isConst()
                  ? coff_loader::getCheckedX64StackProbeCall(Image, Op.Addr)
                  : std::nullopt;
          if (Probe && Probe->Helper.Begin == Op.Inputs[0].Offset &&
              libc::stackProbeEffect(Image, Op.Inputs[0].Offset) ==
                  libc::StackProbeEffect::Probe)
            Checked = Next;
          else
            Reset();
          continue;
        }
        if (Op.Opcode == NdOp::INT_SUB && Op.NumInputs == 2 &&
            Op.Output == SP && Op.Inputs[0] == SP && IsWhole(Op.Inputs[1]) &&
            Checked.count(Op.Inputs[1].Offset))
          Allocations.emplace(Op.Addr, Op.Seq);
        // A function that uses the x87 stack hands its state to memory
        // before each call and takes it back after (X87ContextExport,
        // X87ContextRefresh). That moves x87 state only and writes no general
        // register, so the size a probe checked lives on past it.
        if (isX87CallStateTransfer(Op))
          continue;
        // Calls other than the authenticated probe, and opaque effects,
        // supply no register-preservation evidence here.
        if (Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC) {
          Reset();
          continue;
        }
        if (!Op.Output.isReg() || !Op.Output.Size)
          continue;
        const bool Copy = Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                          IsWhole(Op.Output) && IsWhole(Op.Inputs[0]);
        const bool CopiesChecked = Copy && Checked.count(Op.Inputs[0].Offset);
        const bool CopiesNext = Copy && Next.count(Op.Inputs[0].Offset);
        // A partial write invalidates a whole held value too.
        Forget(Checked, Op.Output);
        Forget(Next, Op.Output);
        if (CopiesChecked)
          Checked.insert(Op.Output.Offset);
        if (CopiesNext) {
          Next.insert(Op.Output.Offset);
        } else if (Overlaps(Op.Output, x86reg::RAX)) {
          // RAX takes the size of the next probe, as may the register it
          // copies.
          Next = {x86reg::RAX};
          if (Copy)
            Next.insert(Op.Inputs[0].Offset);
        }
      }
    }
  }
  if (Allocations.empty())
    return {};
  ProbedSubtractions Found;
  auto &Definitions = Found.Definitions;
  auto &Bases = Found.Bases;
  const auto IsRegister = [](const MedVar &V, uint64_t Offset) {
    return V.Kind == MedVar::Reg && V.RegOff == Offset && V.Size == 8;
  };
  for (const MedBlock &Block : Func.Blocks) {
    if (!Charge(1 + Block.Ops.size()))
      return {};
    // Fresh SSA conversion may name the probed RAX value with a temporary.
    // Its native identity is proved above; match the exact subtraction and
    // its width, not the temporary's register spelling.
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead && Allocations.count({Op.Addr, Op.OriginSeq}) &&
          Op.Opcode == NdOp::INT_SUB && Op.NumInputs == 2 &&
          IsRegister(Op.Output, x86reg::RSP) &&
          IsRegister(Op.Inputs[0], x86reg::RSP) && Op.Inputs[1].Size == 8) {
        Definitions.push_back(&Op);
        Bases.push_back(Op.Inputs[0]);
      }
  }
  return Found;
}
} // namespace

std::vector<ProvenStackOffsetRange>
probedStackAllocations(const MedFunc &Func, const LowFunc &Source,
                       const BinaryImage &Image, size_t &Remaining) {
  const auto Charge = [&](size_t Count) {
    if (Count > Remaining) {
      Remaining = 0;
      return false;
    }
    Remaining -= Count;
    return true;
  };
  const ProbedSubtractions Found =
      probedSubtractions(Func, Source, Image, Remaining);
  const auto &Definitions = Found.Definitions;
  const auto &Bases = Found.Bases;
  // One allocation can lower the stack pointer another then starts from, as
  // two `_alloca` calls in a row do. Each round bounds the bases the
  // allocations proven so far reach, until a round proves no more.
  std::vector<ProvenStackOffsetRange> Result;
  std::vector<bool> Proven(Definitions.size(), false);
  constexpr int64_t Maximum = coff_loader::X64StackProbeCall::MaximumAllocation;
  for (bool Grew = true; Grew;) {
    Grew = false;
    std::vector<size_t> Pending;
    std::vector<MedVar> PendingBases;
    for (size_t I = 0; I < Definitions.size(); ++I)
      if (!Proven[I]) {
        Pending.push_back(I);
        PendingBases.push_back(Bases[I]);
      }
    if (Pending.empty() || !Charge(Pending.size() + Func.Blocks.size()))
      break;
    const auto Ranges = entryStackOffsetRangesFromProvenDefinitions(
        Func, PendingBases, Result, Image.Arch, Image.abiFormat(),
        Func.EntryKind);
    for (size_t J = 0; J < Pending.size(); ++J)
      if (Ranges[J] && Ranges[J]->Min >= INT64_MIN + Maximum) {
        Result.push_back({Definitions[Pending[J]],
                          nullptr,
                          {Ranges[J]->Min - Maximum, Ranges[J]->Max}});
        Proven[Pending[J]] = true;
        Grew = true;
      }
  }
  return Result;
}

std::vector<ProvenStackAllocation>
probedStackAllocationDefinitions(const MedFunc &Func, const LowFunc &Source,
                                 const BinaryImage &Image, size_t &Remaining) {
  std::vector<ProvenStackAllocation> Result;
  for (const MedOp *Definition :
       probedSubtractions(Func, Source, Image, Remaining).Definitions)
    Result.push_back(
        {Definition, coff_loader::X64StackProbeCall::MaximumAllocation});
  return Result;
}

} // namespace neverd::x64_stack_probe
