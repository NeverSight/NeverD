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
#include <iterator>

namespace neverd {

llvm::ArrayRef<AArch64LinuxAlternative>
aarch64LinuxAlternativesFrom(const BinaryImage &Image, va_t Address) {
  if (!Image.AArch64LinuxKernel)
    return {};
  const auto Alts = llvm::ArrayRef(Image.AArch64LinuxKernel->Alternatives);
  if (Alts.empty())
    return {};
  const auto It =
      std::lower_bound(Alts.begin(), Alts.end(), Address,
                       [](const auto &Alt, va_t VA) { return Alt.Site < VA; });
  return llvm::ArrayRef(It, Alts.end());
}

bool aarch64LinuxAlternativeIsCurrent(const BinaryImage &Image,
                                      const AArch64LinuxAlternative &Alt) {
  if (Image.BytePatchRanges.empty())
    return true;
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto [Callback, Extent] = Kernel.NopCallback;
  const auto Size = Extent && Alt.Replacement == Callback ? Extent : Alt.Size;
  return !Image.hasBytePatchIn(Alt.Site, Alt.Size) &&
         !Image.hasBytePatchIn(Alt.Replacement, Size) &&
         !Image.hasBytePatchIn(Kernel.TableStart, Kernel.TableSize);
}

void liftLinuxAlternative(const AArch64LinuxAlternative &Alt,
                          std::vector<LowOp> &Ops) {
  const bool Direct = Alt.DirectTarget != InvalidVA;
  const auto Target = Direct                ? Alt.DirectTarget
                      : Alt.ReplacementNops ? Alt.continuation()
                                            : Alt.Replacement;
  if (Direct || std::all_of(Ops.begin(), Ops.end(), [](const LowOp &Op) {
        return Op.Opcode == NdOp::NOP;
      }))
    Ops.clear();
  std::vector<LowOp> Guard;
  Guard.reserve(3 + Ops.size());
  LiftStateBase Lift(Alt.Site, 4, Guard);
  const NdVar Applied = Lift.makeTemp(4);
  Lift.emitIntrinsic(Intrinsic::A64_LinuxAlternativeApplied, Applied,
                     {NdVar::scalar(Alt.Capability, 2)});
  const NdVar Take = Lift.makeTemp(1);
  Lift.emit(Direct && !Alt.BranchWhenApplied ? NdOp::INT_EQUAL
                                             : NdOp::INT_NOTEQUAL,
            Take, {Applied, NdVar::scalar(0, 4)});
  Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(Target, 8), Take});
  // The guard is synthetic. The original operations keep their sequence
  // numbers for typed calls and source mappings.
  if (!Ops.empty())
    for (auto &Op : Guard)
      Op.Seq = -1;
  Guard.insert(Guard.end(), std::make_move_iterator(Ops.begin()),
               std::make_move_iterator(Ops.end()));
  Ops = std::move(Guard);
}

llvm::ArrayRef<AArch64LinuxJumpLabel>
aarch64LinuxJumpLabelsFrom(const BinaryImage &Image, va_t Address) {
  if (!Image.AArch64LinuxKernel)
    return {};
  const auto Labels = llvm::ArrayRef(Image.AArch64LinuxKernel->JumpLabels);
  const auto It =
      std::lower_bound(Labels.begin(), Labels.end(), Address,
                       [](const auto &L, va_t VA) { return L.Site < VA; });
  return llvm::ArrayRef(It, Labels.end());
}

bool aarch64LinuxJumpLabelIsCurrent(const BinaryImage &Image,
                                    const AArch64LinuxJumpLabel &Label) {
  return Image.BytePatchRanges.empty() ||
         (!Image.hasBytePatchIn(Label.Site, 4) &&
          !Image.hasBytePatchIn(Label.Record, 16));
}

void liftLinuxJumpLabel(const AArch64LinuxJumpLabel &Label,
                        std::vector<LowOp> &Ops) {
  Ops.clear();
  LiftStateBase Lift(Label.Site, 4, Ops);
  const NdVar Selected = Lift.makeTemp(4);
  Lift.emitIntrinsic(Intrinsic::A64_LinuxAlternativeApplied, Selected,
                     {NdVar::dataAddress(Label.KeyAndFlags, 8),
                      NdVar::scalar(Label.InitiallyTaken, 1)});
  const NdVar Take = Lift.makeTemp(1);
  Lift.emit(NdOp::INT_NOTEQUAL, Take, {Selected, NdVar::scalar(0, 4)});
  Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(Label.Target, 8), Take});
}

void bindLinuxAlternativeInstruction(const AArch64LinuxAlternative &Alt,
                                     va_t Storage, std::vector<LowOp> &Ops) {
  for (auto &Op : Ops) {
    Op.Addr = Storage;
    if ((Op.Opcode != NdOp::BRANCH && Op.Opcode != NdOp::COND_BR &&
         Op.Opcode != NdOp::CALL) ||
        !Op.NumInputs || !Op.Inputs[0].isConst())
      continue;
    auto &Target = Op.Inputs[0].Offset;
    if (Target - Alt.Site < Alt.Size)
      Target = Alt.Replacement + (Target - Alt.Site);
  }
}

void liftLinuxAlternativeBranch(const BinaryImage &Image, va_t Site,
                                std::vector<LowOp> &Ops) {
  const auto Alts = aarch64LinuxAlternativesFrom(Image, Site);
  if (!Alts.empty() && Alts.front().Site == Site &&
      Alts.front().DirectTarget != InvalidVA &&
      aarch64LinuxAlternativeIsCurrent(Image, Alts.front())) {
    liftLinuxAlternative(Alts.front(), Ops);
    return;
  }
  const auto Labels = aarch64LinuxJumpLabelsFrom(Image, Site);
  if (!Labels.empty() && Labels.front().Site == Site &&
      aarch64LinuxJumpLabelIsCurrent(Image, Labels.front()))
    liftLinuxJumpLabel(Labels.front(), Ops);
}

} // namespace neverd
