//===- AArch64CountedClear.h - Counted zero-store footprints ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_AARCH64COUNTEDCLEAR_H
#define NEVERD_PIPELINE_AARCH64COUNTEDCLEAR_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/AArch64LinuxTargets.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace neverd::pipeline_detail {

struct CountedClear {
  va_t Start;
  uint16_t Bytes;
};

// The module lattice widens a loop-carried pointer. Recover only the write
// footprint, never a register value: Xbase advances by exactly the number of
// bytes subtracted from Xcount on each iteration, until Xcount reaches zero.
inline std::optional<CountedClear>
aarch64CountedClear(const BinaryImage &Img, const LowFunc &F, const LowBlock &B,
                    const std::map<int, size_t> &Positions,
                    const std::set<va_t> &Entries, size_t &Work,
                    bool &Exhausted) {
  if (!Img.AArch64LinuxKernel || Img.Arch != Arch::AArch64 ||
      Img.IsRelocatable || F.AnalysisOnly || !F.hasCompleteLiftCoverage() ||
      B.Preds.size() != 2 || B.Succs.size() != 2 ||
      !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
      B.StartAddr < 12 || B.EndAddr <= B.StartAddr ||
      B.EndAddr - B.StartAddr <= 8 || (B.StartAddr | B.EndAddr) % 4)
    return std::nullopt;
  auto Other = [&](const auto &Edges) -> const LowBlock * {
    if ((Edges[0] == B.Id) == (Edges[1] == B.Id))
      return nullptr;
    auto It = Positions.find(Edges[0] == B.Id ? Edges[1] : Edges[0]);
    return It == Positions.end() ? nullptr : &F.Blocks[It->second];
  };
  const auto *Pre = Other(B.Preds);
  const auto *Exit = Other(B.Succs);
  const va_t First = B.StartAddr - 12, End = B.EndAddr;
  if (!Pre || !Exit || Pre->StartAddr > First || Pre->EndAddr != B.StartAddr ||
      Pre->Succs.size() != 1 || !Pre->hasSucc(B.Id) || Exit->StartAddr != End)
    return std::nullopt;

  // Each unrolled pair consumes sixteen bytes. Only unshifted SUBS #imm12
  // is accepted. Charge the one span read and patch queries once per block.
  const uint64_t Pairs = (End - B.StartAddr - 8) / 4;
  if (Pairs > 0xfff / 16 || B.InstructionBoundaries.size() != Pairs + 2 ||
      Pre->InstructionBoundaries.size() < 3)
    return std::nullopt;
  const auto &K = *Img.AArch64LinuxKernel;
  const auto Charge = [&](size_t N) {
    if (Work < N) {
      Exhausted = true;
      return false;
    }
    Work -= N;
    return true;
  };
  if ((K.TableSize && K.AlternativeSites.empty()) || !Charge(Pairs + 5) ||
      !Charge(llvm::SaturatingMultiply(Img.Segments.size(), size_t{5})) ||
      !Charge(llvm::SaturatingMultiply(Img.Sections.size(), size_t{6})) ||
      !Charge(llvm::SaturatingMultiply(Img.BytePatchRanges.size(), size_t{2})))
    return std::nullopt;
  const uint8_t *Code = Img.readVA(First, End - First);
  if (!Code || !Img.isCodeRange(First, End - First))
    return std::nullopt;
  auto Word = [&](size_t I) { return readLE<uint32_t>(Code + I * 4); };
  const unsigned Base = Word(0) & 31;
  const unsigned Limit = Word(1) & 31;
  const unsigned Count = Word(2) & 31;
  const auto Start = aarch64::decodePCRelativeAddress(Word(0), First);
  const auto Stop = aarch64::decodePCRelativeAddress(Word(1), First + 4);
  const unsigned Step = static_cast<unsigned>(Pairs * 16);
  // SUB Xcount,Xlimit,Xbase; ...; SUBS Xcount,Xcount,#step; B.NE.
  if (!Start || !Stop || *Stop == InvalidVA || *Stop <= *Start ||
      *Stop - *Start > UINT16_MAX || (*Stop - *Start) % Step || Base == 31 ||
      Limit == 31 || Count == 31 || Base == Limit || Base == Count ||
      Word(2) != (0xcb000000 | (Base << 16) | (Limit << 5) | Count) ||
      Word(Pairs + 3) != (0xf1000000 | (Step << 10) | (Count << 5) | Count) ||
      branch::withA64ConditionalBranchDisplacement(
          0x54000001, -int64_t(End - 4 - B.StartAddr)) != Word(Pairs + 4))
    return std::nullopt;
  for (size_t I = 0; I < Pairs; ++I)
    if (Word(I + 3) != (0xa8817c1f | (Base << 5))) // stp xzr,xzr,[Xbase],#16
      return std::nullopt;

  // A second entry could supply an unrelated pointer or count. No full
  // symbol scans here: the same entry set drove this module's CFGs.
  const auto Known = std::upper_bound(
      Img.KnownCodeRanges.begin(), Img.KnownCodeRanges.end(), First,
      [](va_t PC, const auto &Range) { return PC < Range.first; });
  const auto Text = std::upper_bound(K.EmbeddedTextStarts.begin(),
                                     K.EmbeddedTextStarts.end(), First);
  const auto Jump =
      std::lower_bound(K.JumpLabels.begin(), K.JumpLabels.end(), First,
                       [](const auto &J, va_t PC) { return J.Site < PC; });
  const auto Data = Img.DataInCode.lower_bound(First);
  if ((Known != Img.KnownCodeRanges.end() && Known->first < End) ||
      (Text != K.EmbeddedTextStarts.end() && *Text < End) ||
      (Jump != K.JumpLabels.end() && Jump->Site < End) ||
      (Data != Img.DataInCode.end() && *Data < End) ||
      Img.hasUnappliedCodeRelocation(First, End - First) ||
      K.mayPatchInstructions(Img, First, End) ||
      !K.exceptionSitesIn(First, End).empty())
    return std::nullopt;
  for (va_t PC = First; PC < End; PC += 4) {
    if (K.isReplacementStorage(PC))
      return std::nullopt;
    if (PC != First &&
        (PC == Img.Entry || PC == F.Entry || F.ModuleAnalysisRoots.count(PC) ||
         F.OrdinaryModuleAnalysisRoots.count(PC) ||
         Img.VerifiedFunctionEntries.count(PC) ||
         Img.RuntimeFunctionAddrs.count(PC) ||
         Img.CodeNamedFunctionStarts.count(PC) || Entries.count(PC)))
      return std::nullopt;
  }
  // An external fixup or patched transfer may enter without running
  // the preheader. Charge the site-ordered tables only after matching.
  if (!Charge(K.JumpLabels.size()) || !Charge(K.Alternatives.size()) ||
      !Charge(K.ReplacementTransfers.size()) ||
      !Charge(K.ExceptionSites.size()) ||
      linux_arm64::hasMetadataTarget(K, First + 4, End))
    return std::nullopt;
  return CountedClear{*Start, static_cast<uint16_t>(*Stop - *Start)};
}

} // namespace neverd::pipeline_detail

#endif // NEVERD_PIPELINE_AARCH64COUNTEDCLEAR_H
