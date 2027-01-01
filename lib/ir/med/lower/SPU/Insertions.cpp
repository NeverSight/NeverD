//===- Insertions.cpp - Cell SPU source insertions ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep partial register reads visible before SSA and argument recovery.
/// The original function must still replay individual instructions.
///
//===----------------------------------------------------------------------===//

#include "Insertions.h"

#include "neverd/lift/SPU/SPUInsertion.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace neverd::spu {

std::optional<LowFunc> projectInsertions(const BinaryImage &Image,
                                         const LowFunc &Source) {
  // A change in operation numbering must never invalidate references
  // to a specific operation or a temporary with a longer lifetime.
  if (Image.Arch != Arch::SPU || Source.AnalysisOnly ||
      !Source.JumpTables.empty() || !Source.ValueDispatches.empty() ||
      !Source.FunctionTemporaries.empty() ||
      !Source.RelocatedInstructionAddressOccurrences.empty() ||
      !Source.RelocatedInstructionScalarModelOccurrences.empty())
    return std::nullopt;
  std::optional<LowFunc> Result;
  for (size_t I = 0; I < Source.Blocks.size(); ++I) {
    const auto &Block = Source.Blocks[I];
    if (Block.InstructionBoundaries.empty())
      continue;
    if (auto E = validateLowInstructionBoundaries(Block)) {
      // Let the ordinary conversion diagnose the original evidence.
      llvm::consumeError(std::move(E));
      return std::nullopt;
    }
    InsertionShuffles Reader;
    LowBlock *Into = nullptr;
    size_t Written = 0;
    for (size_t J = 0; J < Block.InstructionBoundaries.size(); ++J) {
      const auto &Boundary = Block.InstructionBoundaries[J];
      if (Boundary.Size != kInstructionBytes || Boundary.DelaySlot)
        return std::nullopt;
      const auto *Bytes = Image.readVA(Boundary.Address, Boundary.Size);
      if (!Bytes)
        return std::nullopt;
      auto Ops = llvm::ArrayRef<LowOp>(Block.Ops).slice(Boundary.FirstOp,
                                                        Boundary.OpCount);
      auto Short = Reader.read(
          Boundary.Address, llvm::support::endian::read32be(Bytes),
          [&](llvm::ArrayRef<LowOp> Original) { return Original == Ops; });
      const bool Replace = !Short.empty() && Short.size() < Ops.size();
      if (Replace) {
        if (!Result)
          Result.emplace(Source);
        Into = &Result->Blocks[I];
        Ops = Short;
      }
      if (Into) {
        auto &B = Into->InstructionBoundaries[J];
        B.FirstOp = Written;
        B.OpCount = Ops.size();
        auto First = Into->Ops.begin() + Written;
        const auto End = std::copy(Ops.begin(), Ops.end(), First);
        // The replacement has the original PC, but no one-to-one
        // operation numbers in the independently executable lift.
        if (Replace)
          for (auto It = First; It != End; ++It)
            It->Seq = -1;
      }
      Written += Ops.size();
    }
    if (Into)
      Into->Ops.resize(Written);
  }
  return Result;
}
} // namespace neverd::spu
