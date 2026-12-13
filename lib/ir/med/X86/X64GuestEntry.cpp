//===- X64GuestEntry.cpp - Linux guest machine-state inputs ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recover native register inputs and the physical startup transfer without
/// inferring a hypervisor ABI or converting a branch into a C call.
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X64GuestEntry.h"

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/X86/X64LinuxBoot.h"
#include "neverd/lift/X86/X86GuestExchange.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LinuxKernelTypes.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd {

// The decoder only emits the selector reload for a proven straight-line
// code32 prefix and a mapped far transfer to the very next instruction.
static bool isPVHEntry(const BinaryImage &Image, const MedFunc &Func) {
  if (Image.Arch != Arch::X64 || !Image.ELFMetadata ||
      !Image.ELFMetadata->XenPhysical32Entry ||
      Image.ELFMetadata->XenPhysical32Entry->VirtualAddress != Func.Entry ||
      Func.SkippedSSA || Func.Blocks.empty() || !isLinuxKernelTypeImage(Image))
    return false;
  const auto &Entry = Func.Blocks.front();
  return Entry.StartAddr == Func.Entry && Entry.Preds.empty() &&
         Entry.ExceptionalPreds.empty() &&
         llvm::any_of(Entry.Ops, [](const MedOp &Op) {
           return !Op.Dead && Op.Opcode == NdOp::INTRINSIC &&
                  Op.NumInputs == 2 && Op.Inputs[0].isConst() &&
                  Op.Inputs[0].ConstVal == uint64_t(Intrinsic::X86LoadCS);
         });
}

llvm::SmallVector<MedVar, 4> x64GuestEntryRegisters(const BinaryImage &Image,
                                                    const MedFunc &Func) {
  llvm::SmallVector<MedVar, 4> Result;
  if (Func.SkippedSSA || Func.Blocks.empty())
    return Result;
  const auto &Entry = Func.Blocks.front();
  if (!Entry.Preds.empty() || !Entry.ExceptionalPreds.empty())
    return Result;
  const bool PVH = isPVHEntry(Image, Func);
  llvm::SmallVector<const MedVar *, 8> Seeds;
  for (const MedOp &Op : Entry.Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    const auto &V = Op.Output;
    if (V.Kind != MedVar::Reg || V.SSAVer != 0 ||
        !llvm::is_contained(X86GuestRegisters, V.RegOff) ||
        !med_calling_conv_detail::isEntryLiveInCopy(Op, V.RegOff) ||
        Op.Inputs[0].RegOff != V.RegOff || Op.Inputs[0].Size != V.Size ||
        llvm::any_of(Func.Params,
                     [&](const MedVar &P) { return P.RegOff == V.RegOff; }))
      continue;
    if (PVH && V.Size == 4 && V.RegOff == x86reg::RBX)
      Result.push_back(V);
    else if (V.Size == 8)
      Seeds.push_back(&V);
  }
  if (Seeds.empty() || !isLinuxKernelTypeImage(Image))
    return Result;
  auto Observe = [&](const MedVar &Input, unsigned Lane) {
    if (Input.Kind != MedVar::Reg || Input.Size != 8 ||
        Input.RegOff != X86GuestRegisters[Lane])
      return;
    if (llvm::any_of(Seeds, [&](const MedVar *V) { return *V == Input; }) &&
        !llvm::is_contained(Result, Input))
      Result.push_back(Input);
  };
  for (const auto &Block : Func.Blocks) {
    const MedOp *Pair = nullptr;
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::CONCAT && Op.Output.Size == 16 &&
          Op.NumInputs == 2)
        Pair = &Op;
      if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs != 8 ||
          !Op.Inputs[0].isConst() || Op.Output.Size != 64 ||
          (Op.Inputs[0].ConstVal != uint64_t(Intrinsic::X86GuestVmcall) &&
           Op.Inputs[0].ConstVal != uint64_t(Intrinsic::X86GuestVmmcall)))
        continue;
      for (unsigned I = 0; I < 6; ++I)
        Observe(Op.Inputs[I + 1], I);
      if (Pair && Pair->Addr == Op.Addr && Pair->Output == Op.Inputs[7] &&
          Op.Inputs[7].Size == 16) {
        Observe(Pair->Inputs[0], 7);
        Observe(Pair->Inputs[1], 6);
      }
    }
  }
  return Result;
}

std::optional<X64LinuxBootJump> x64LinuxBootJump(const BinaryImage &Image,
                                                 const MedFunc &Func,
                                                 const MedBlock &Block,
                                                 const MedOp &Branch) {
  // A boot entry changes stacks. It cannot pass the ordinary tail-call
  // restoration check, and must not push another return address.
  if (!isPVHEntry(Image, Func) || Func.Blocks.size() != 2 ||
      Block.Ops.empty() || &Block.Ops.back() != &Branch ||
      &Block != &Func.Blocks.back() || Block.Preds.size() != 1 ||
      Block.Preds.front() != Func.Blocks.front().Id ||
      !Block.ExceptionalPreds.empty() || !Block.Succs.empty() ||
      !Block.ExceptionalSuccs.empty() || !Func.JumpTables.empty() ||
      !Func.TruncatedPathAddresses.empty() ||
      Func.UnsafeIndirectBranchAddresses.contains(Branch.Addr) ||
      Branch.Opcode != NdOp::INDIR_BR || Branch.NumInputs != 1 ||
      Branch.Inputs[0].Size != 8 || !Branch.Inputs[0].isConst() ||
      Branch.Inputs[0].ConstVal != Image.Entry || Image.Entry > UINT32_MAX)
    return std::nullopt;

  // The ELF entry is a physical address. Require that the note maps it
  // exactly to the start of this executable section in the same load.
  const auto &Note = *Image.ELFMetadata->XenPhysical32Entry;
  const auto *Text = Image.getSectionFor(Func.Entry);
  if (!Text || !Text->isExecutable() || Text->Size != Text->FileSz ||
      Image.getSectionFor(Branch.Addr) != Text ||
      Note.PhysicalAddress < Image.Entry ||
      Func.Entry - Text->VA != Note.PhysicalAddress - Image.Entry)
    return std::nullopt;

  // Only the final explicit, full-width boot argument setup may bind RSI.
  // Do not infer its contents from an earlier call or the image's data.
  const MedOp *Last = nullptr;
  for (const auto &Op : llvm::reverse(Block.Ops)) {
    if (&Op != &Branch && !Op.Dead) {
      Last = &Op;
      break;
    }
  }
  if (!Last || Last->Opcode != NdOp::COPY || Last->NumInputs != 1 ||
      Last->Output.Kind != MedVar::Reg || Last->Output.RegOff != x86reg::RSI ||
      Last->Output.Size != 8 || !Last->Inputs[0].isConst() ||
      !Last->Inputs[0].ConstVal || Last->Inputs[0].ConstVal > UINT32_MAX)
    return std::nullopt;
  return X64LinuxBootJump{Branch.Addr, static_cast<uint32_t>(Image.Entry),
                          static_cast<uint32_t>(Last->Inputs[0].ConstVal)};
}

} // namespace neverd
