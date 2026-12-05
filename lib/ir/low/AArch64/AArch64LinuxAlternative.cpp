//===- AArch64LinuxAlternative.cpp - arm64 Linux alternative edges --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/AArch64LinuxAlternative.h"

#include "neverd/lift/LiftCommon.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>

namespace neverd {

/// Replace a verified one-instruction branch/NOP alternative before the CFG
/// walker classifies the instruction. Both paths use the existing branch,
/// fallthrough and tail-call ownership rules.
void liftLinuxAlternativeBranch(const BinaryImage &Image, va_t Site,
                                std::vector<LowOp> &Ops) {
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto &Branches = Kernel.Branches;
  const auto It = std::lower_bound(
      Branches.begin(), Branches.end(), Site,
      [](const auto &Branch, va_t Address) { return Branch.Site < Address; });
  if (It == Branches.end() || It->Site != Site ||
      (!Image.BytePatchRanges.empty() &&
       (Image.hasBytePatchIn(Site, 4) ||
        Image.hasBytePatchIn(It->Replacement, 4) ||
        Image.hasBytePatchIn(Kernel.TableStart, Kernel.TableSize))))
    return;
  Ops.clear();
  LiftStateBase Lift(Site, 4, Ops);
  const NdVar Applied = Lift.makeTemp(4);
  Lift.emitIntrinsic(Intrinsic::A64_LinuxAlternativeApplied, Applied,
                     {NdVar::scalar(It->Capability, 2)});
  const NdVar Take = Lift.makeTemp(1);
  Lift.emit(It->BranchWhenApplied ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL, Take,
            {Applied, NdVar::scalar(0, 4)});
  Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(It->Target, 8), Take});
}

} // namespace neverd
