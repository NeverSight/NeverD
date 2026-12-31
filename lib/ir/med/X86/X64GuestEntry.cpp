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

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X64LinuxBoot.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LinuxKernelTypes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <array>
#include <bit>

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

bool isI386LinuxSysenter(const BinaryImage &Image, va_t Entry) {
  if (Image.Arch != Arch::X86 || !Image.isELF())
    return false;
  const auto *S = Image.findSymbolAt(Entry);
  return S && S->Name == "entry_SYSENTER_32" && S->IsFunc && S->Size &&
         !S->IsBoundaryGuess && S->Origin == NameOrigin::Stated &&
         isLinuxKernelTypeImage(Image) && Image.isCodeRange(Entry, S->Size) &&
         !Image.functionHasBytePatch(Entry);
}

bool x86LinuxStackAdjustmentFlags(const BinaryImage &Image, const MedFunc &Func,
                                  const MedOp &Op, unsigned Bytes) {
  // Arithmetic flags observe numeric SP bits, not the address assigned to
  // a private frame. Restrict the substitution to flag terms of the very
  // instruction that adjusts SP, never the adjustment or a memory use.
  if (Op.OriginSeq < 0 || Op.NumInputs != 2 ||
      (Image.Arch != Arch::X86 && Image.Arch != Arch::X64) ||
      Bytes != Image.getPointerSize() || Func.SkippedSSA ||
      Func.EntryKind != StackEntryKind::Call || Func.DoesNotReturn ||
      Func.AnalystStackFrame || Func.Blocks.empty())
    return false;
  switch (Op.Opcode) {
  case NdOp::INT_EQUAL: // ZF
  case NdOp::INT_SLESS: // SF
  case NdOp::INT_LESS:  // CF
  case NdOp::INT_CARRY:
  case NdOp::INT_SBOR: // OF
  case NdOp::INT_SOVF:
    if (Op.Output.Kind != MedVar::Flag)
      return false;
    break;
  case NdOp::SUBBYTES: // PF: low byte of the result
  case NdOp::INT_XOR:  // AF: both SP versions
    if (Op.Output.Kind != MedVar::Temp)
      return false;
    break;
  default:
    return false;
  }
  const auto &Entry = Func.Blocks.front();
  if (!Entry.isFunctionEntry(Func.Entry) || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty() || !Image.isELF())
    return false;
  // ADD/SUB ESP, imm8/imm32 or their REX.W counterparts. A different
  // instruction using the same register has no such provenance.
  const unsigned Prefix = Image.Arch == Arch::X64;
  const auto *Code = Image.readVA(Op.Addr, Prefix + 2);
  if (!Code || (Prefix && Code[0] != 0x48))
    return false;
  const auto Opcode = Code[Prefix], ModRM = Code[Prefix + 1];
  if ((Opcode != 0x83 && Opcode != 0x81) || (ModRM != 0xec && ModRM != 0xc4))
    return false;
  return isLinuxKernelTypeImage(Image) &&
         !Image.hasBytePatchIn(Op.Addr, Prefix + (Opcode == 0x83 ? 3 : 6));
}

std::optional<unsigned> x86LinuxEntryStackBound(const BinaryImage &Image,
                                                const MedFunc &Func,
                                                const MedOp &Op) {
  if (Op.NumInputs != 2 ||
      (Op.Opcode != NdOp::INT_LESS && Op.Opcode != NdOp::INT_LESSEQUAL))
    return std::nullopt;
  const auto IsStack = [](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == x86reg::RSP;
  };
  const unsigned Side = IsStack(Op.Inputs[0]) ? 0 : 1;
  const auto &SP = Op.Inputs[Side], &Arg = Op.Inputs[1 - Side];
  if (!IsStack(SP) || SP.SSAVer || Arg.Kind != MedVar::Reg ||
      Arg.RegOff == x86reg::RSP || Arg.SSAVer ||
      SP.Size != Image.getPointerSize() || Arg.Size != SP.Size ||
      (Image.Arch != Arch::X64 && Image.Arch != Arch::X86) || Func.SkippedSSA ||
      Func.EntryKind != StackEntryKind::Call || Func.DoesNotReturn ||
      Func.Blocks.empty() || !Image.isELF() || !isLinuxKernelTypeImage(Image))
    return std::nullopt;
  const auto &Entry = Func.Blocks.front();
  if (!Entry.isFunctionEntry(Func.Entry) || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty() ||
      !llvm::any_of(Func.Params, [&](const MedVar &P) {
        return P.Id == Arg.Id && P.Size == Arg.Size && P.RegOff == Arg.RegOff;
      }))
    return std::nullopt;
  // Check the original value, not merely a register number. A stack
  // switch, post-call version or local stack object is not this bound.
  for (const auto &Seed : Entry.Ops) {
    if (Seed.Opcode != NdOp::COPY)
      break;
    if (Seed.Output == SP && Seed.Output.Size == SP.Size &&
        med_calling_conv_detail::isEntryLiveInCopy(Seed, SP.RegOff))
      return Side;
  }
  return std::nullopt;
}

std::optional<uint32_t> i386LinuxEntryStackRead(const BinaryImage &Image,
                                                const MedFunc &Func,
                                                const MedOp &Load) {
  // entry_32.S: movl TSS_entry2task_stack(%esp), %esp. A matching
  // displacement alone cannot prove the pushes have been unwound.
  if (Func.Name != "entry_SYSENTER_32" || Load.Opcode != NdOp::LOAD ||
      Load.Output.Size != 4 || Load.NumInputs != 1 || Func.SkippedSSA ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load.MemoryOrdering != NdMemoryOrdering::None ||
      !isI386LinuxSysenter(Image, Func.Entry))
    return std::nullopt;
  const auto *Code = Image.readVA(Load.Addr, 3);
  if (!Code || Code[0] != 0x8b || Code[2] != 0x24 ||
      (Code[1] != 0x64 && Code[1] != 0xa4))
    return std::nullopt;
  const bool Short = Code[1] == 0x64;
  const auto *Bytes = Image.readVA(Load.Addr, Short ? 4 : 7);
  if (!Bytes)
    return std::nullopt;
  const int32_t Displacement =
      Short ? int8_t(Bytes[3])
            : int32_t(llvm::support::endian::read32le(Bytes + 3));
  if (Displacement <= 0 ||
      entryStackOffset(Func, Load.Inputs[0], Image.Arch, Image.abiFormat(),
                       Func.EntryKind) != Displacement)
    return std::nullopt;
  return uint32_t(Displacement);
}

void bindX86EntryHighBytes(std::vector<MedOp> &Seeds,
                           llvm::function_ref<MedVar(uint64_t)> Word) {
  // The SSA live-in set tracks offsets separately. A DH read still
  // requires two bytes of the EDX parameter, even if there is no DX read.
  const auto Count = Seeds.size();
  std::array<size_t, 4> Base, High;
  Base.fill(Count);
  High.fill(Count);
  for (size_t I = 0; I < Count; ++I) {
    const auto &V = Seeds[I].Output;
    if (V.Kind != MedVar::Reg)
      continue;
    const auto Reg = V.RegOff / 8;
    if (Reg >= High.size() ||
        !med_calling_conv_detail::isEntryLiveInCopy(Seeds[I], V.RegOff))
      continue;
    if (V.Size == 1 && V.RegOff % 8 == 1)
      High[Reg] = I;
    if (V.RegOff % 8 == 0 && (V.Size == 2 || V.Size == 4 || V.Size == 8) &&
        (Base[Reg] == Count || Seeds[Base[Reg]].Output.Size > V.Size))
      Base[Reg] = I;
  }

  bool Changed = false;
  for (unsigned R = 0; R < High.size(); ++R) {
    if (High[R] == Count)
      continue;
    if (Base[R] == Count) {
      MedOp Input;
      Input.Addr = Seeds[High[R]].Addr;
      Input.Opcode = NdOp::COPY;
      Input.Output = Word(R * 8);
      Input.addInput(Input.Output);
      Base[R] = Seeds.size();
      Seeds.push_back(std::move(Input));
    }
    auto &Byte = Seeds[High[R]];
    Byte.Opcode = NdOp::SUBBYTES;
    Byte.Inputs[0] = Seeds[Base[R]].Output;
    Byte.addInput(MedVar::makeConst(1, 4, ConstantAddressProvenance::Scalar));
    Changed = true;
  }
  // All identity copies must precede the extractions, including a word
  // created above whose first real definition might be on another path.
  if (Changed)
    std::stable_partition(Seeds.begin(), Seeds.end(), [](const MedOp &Op) {
      return Op.Opcode == NdOp::COPY;
    });
}

llvm::SmallVector<MedVar, 4> x86LinuxEntryRegisters(const BinaryImage &Image,
                                                    const MedFunc &Func) {
  llvm::SmallVector<MedVar, 4> Result;
  if (Func.SkippedSSA || Func.Blocks.empty() || !Image.isELF() ||
      !isLinuxKernelTypeImage(Image))
    return Result;
  const auto &Entry = Func.Blocks.front();
  if (!Entry.isFunctionEntry(Func.Entry) || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty())
    return Result;

  // A loop at the entry address gets its seeds in a synthetic preheader,
  // not in the machine block reached by the backedge.
  // Index the exact entry definitions, not all reads of a register number.
  // A PHI input after a call can name a clobber of the very same register.
  std::array<const MedVar *, 4 * (x86reg::R15 / 8 + 1)> Seeds{};
  const auto Eligible = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.SSAVer == 0 &&
           isX86EntryGPR(Image.Arch, V.RegOff,
                         x86LinuxEntryCaptureBytes(V.Size));
  };
  const auto Slot = [](const MedVar &V) {
    return V.RegOff / 8 * 4 + std::countr_zero(V.Size);
  };
  unsigned Pending = 0;
  for (const MedOp &Op : Entry.Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    const auto &V = Op.Output;
    if (!Eligible(V) ||
        !med_calling_conv_detail::isEntryLiveInCopy(Op, V.RegOff) ||
        Op.Inputs[0].RegOff != V.RegOff || Op.Inputs[0].Size != V.Size ||
        llvm::any_of(Func.Params, [&](const MedVar &P) {
          return P.Id >= 0 && P.RegOff == V.RegOff;
        }))
      continue;
    if (V.Size == 4 && V.RegOff == x86reg::RBX && isPVHEntry(Image, Func))
      Result.push_back(V);
    else {
      Seeds[Slot(V)] = &V;
      ++Pending;
    }
  }
  if (!Pending)
    return Result;

  auto Observe = [&](const MedVar &Input) {
    if (!Eligible(Input))
      return;
    auto &Seed = Seeds[Slot(Input)];
    if (Seed && *Seed == Input) {
      Result.push_back(*Seed);
      Seed = nullptr;
      --Pending;
    }
  };
  // Recovered call operands can outlive their setup copies.
  for (const auto &Call : Func.CallInfos)
    for (const auto &Arg : Call.Args)
      Observe(Arg);
  for (const auto &Block : Func.Blocks) {
    for (const auto &Phi : Block.Phis)
      for (const auto &Arg : Phi.Args)
        Observe(Arg.second);
    for (const MedOp &Op : Block.Ops) {
      if (!Pending)
        return Result;
      // An ABI save/restore, the seed itself, or a speculative return
      // register is not evidence that the body consumes an incoming value.
      if (Op.Dead || Op.PrologueSave ||
          (Op.Opcode == NdOp::RETURN &&
           (Op.NumInputs != 1 || Op.Inputs[0].RegOff == x86reg::RAX)) ||
          (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
           Op.Output == Op.Inputs[0]))
        continue;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Observe(Op.Inputs[I]);
    }
  }
  return Result;
}

bool keepsInterruptedRegisters(const MedFunc &Func, Arch TheArch,
                               BinaryFormat Format) {
  return keepsInterruptedRegisters(TheArch, [&](uint64_t Register) {
    return llvm::any_of(Func.Blocks, [&](const MedBlock &Block) {
      return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
        return Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
               Op.Inputs[1].RegOff == Register &&
               holdsUndefinedIncomingScratch(Func, TheArch, Format,
                                             Op.Inputs[1]);
      });
    });
  });
}

llvm::SmallVector<MedVar, 8>
interruptedRegisters(const MedFunc &Func, Arch TheArch, BinaryFormat Format) {
  llvm::SmallVector<MedVar, 8> Result;
  if (Func.SkippedSSA || !keepsInterruptedRegisters(Func, TheArch, Format))
    return Result;
  const unsigned Word = getTargetRegInfo(TheArch).PointerSize;
  const auto Observe = [&](const MedVar &V) {
    if (V.Kind != MedVar::Reg || V.SSAVer != 0 || V.RegOff == x86reg::RBP ||
        !(isX64EntryVector(TheArch, V.RegOff, V.Size) ||
          (V.Size == Word && isX86EntryGPR(TheArch, V.RegOff, V.Size))) ||
        llvm::is_contained(Result, V) ||
        !isEntryLiveInValue(Func, V, V.RegOff) ||
        llvm::any_of(Func.Params, [&](const MedVar &Param) {
          return Param.RegOff == V.RegOff;
        }))
      return;
    Result.push_back(V);
  };
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 && !Op.Dead &&
          !Op.PrologueSave)
        Observe(Op.Inputs[1]);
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
