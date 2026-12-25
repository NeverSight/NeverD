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

#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/X64ProbedAllocations.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFStackProbe.h"

#include <cstdint>
#include <optional>
#include <set>
#include <utility>

namespace neverd::x64_stack_probe {

namespace {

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
  const std::set<LowOpSite> Allocations =
      probedAllocationSites(Source, Image, Remaining);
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
