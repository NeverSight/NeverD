//===- X64ProbedAllocations.cpp - Probed x64 PE stack allocations --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A page probe walks the size it is handed, so the subtraction after its
/// normal return lowers the stack pointer by a size that fits the stack. The
/// fact holds at that exact subtraction, never at the incoming size: another
/// path or an earlier use may not have probed it.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/X64ProbedAllocations.h"

#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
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

std::set<LowOpSite> probedAllocationSites(const LowFunc &Source,
                                          const BinaryImage &Image,
                                          size_t &Remaining) {
  if (Image.Arch != Arch::X64 || Image.Format != BinaryFormat::COFF)
    return {};
  const auto Charge = [&](size_t Count) {
    if (Count > Remaining) {
      Remaining = 0;
      return false;
    }
    Remaining -= Count;
    return true;
  };
  std::set<LowOpSite> Allocations;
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
        // before each call and takes it back after. That moves x87 state only
        // and writes no general register, so the size a probe checked lives
        // on past it.
        if (lowIntrinsicMovesX87State(Op))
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
  return Allocations;
}

} // namespace neverd::x64_stack_probe
