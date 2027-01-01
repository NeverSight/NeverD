//===- MedCallConventionMIPS.cpp - MIPS o32/n64 scalar call arguments ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// o32 uses four 32-bit argument registers and aligned pairs for 64-bit
/// integers; n64 uses eight 64-bit carriers. TargetRegInfo owns the distinct
/// stack bases. Fixed scalar FP signatures share source parameter placement;
/// aggregate contracts require separate admission.

#include "../../lower/MIPS/PICGlobalPointer.h"

#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MIPS/MIPSEntryRegisters.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

// o32, n32 and n64 give an argument the registers of its position, whatever
// its kind; EABI counts integer and floating arguments apart.
#define NEVERD_MIPS_TARGET(Name, Spelling, Triple)                             \
  extern const CallArgumentConvention Name##CallArguments;                     \
  const CallArgumentConvention Name##CallArguments = {                         \
      .TheArch = Arch::Name,                                                   \
      .ImportArgumentsFromPrototype = true,                                    \
      .PositionalArgumentSlots = !isMIPSEABI(Arch::Name),                      \
      .PairAlignedWideArguments = isMIPSO32(Arch::Name),                       \
      .IntegerParametersUseFullRegisters = !isMIPS64O32(Arch::Name),           \
      .ArgumentsFromCallSetup = true,                                          \
  };
#include "neverd/MIPSTargets.def"

// o32's leading f12/f14 parameters consume integer word positions. Keep
// those logical arguments before the remaining integer carriers, and remove
// only unused GPR placeholders covered by the classified FP prefix.
void orderMIPSO32FloatingParameters(MedFunc &Func, const TargetRegInfo &TRI,
                                    BinaryFormat Fmt) {
  std::vector<MedVar> Prefix;
  std::vector<TypeRef> Types;
  const auto FP = TRI.floatingParamRegs(Fmt);
  for (size_t I = 0; I < FP.size(); ++I) {
    const auto P = llvm::find_if(
        Func.Params, [&](const MedVar &V) { return V.RegOff == FP[I]; });
    if (P == Func.Params.end()) {
      if (I == 0 && llvm::any_of(Func.Params, [&](const MedVar &V) {
            return V.RegOff == FP.back();
          }))
        throw LowToMedConversionError(
            "MIPS o32 FP prefix requires its leading parameter width");
      break;
    }
    const auto Width = Func.FPParamScalarBytes.find(P->RegOff);
    if (Width == Func.FPParamScalarBytes.end() ||
        (Width->second != 4 && Width->second != 8))
      throw LowToMedConversionError("MIPS source requires scalar FP arguments");
    Prefix.push_back(*P);
    Prefix.back().Size = Width->second;
    Types.push_back(NdType::makeFloat(Width->second));
  }
  if (!Prefix.empty()) {
    Types.push_back(NdType::makeInt(4, false));
    const auto Placement =
        placeSourceParameters(TRI.TheArch, Fmt, NdType::makeVoid(), Types);
    const auto &Next = Placement->Parameters.back().front().Location;
    const auto Layout = TRI.integerArgumentLayout(Fmt);
    const size_t UsedWords = Next.Kind == SourceABICarrierKind::Stack
                                 ? Layout.Registers.size()
                                 : Layout.registerIndex(Next.RegisterOffset);
    for (const auto &P : Func.Params) {
      if (TRI.isFPArgReg(P.RegOff, Fmt))
        continue;
      const auto Slot = Layout.registerIndex(P.RegOff);
      if (Slot >= 0 && size_t(Slot) < UsedWords) {
        if (P.Id >= 0)
          throw LowToMedConversionError(
              "MIPS o32 entry reads overlapping FP and integer arguments");
        continue;
      }
      Prefix.push_back(P);
    }
    Func.Params = std::move(Prefix);
  }
}

CalleeEntryRegisters mipsCalleeEntryRegisters(
    const BinaryImage &Image, const LowFunc &Low,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature) {
  return mipsCalleeEntryRegisters(Image, Low, OriginalSignature, nullptr);
}

CalleeEntryRegisters mipsCalleeEntryRegisters(
    const BinaryImage &Image, const LowFunc &Low,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature,
    MIPSForwardedRegisters *Forwarded) {
  if (Forwarded)
    *Forwarded = {};
  if ((!isMIPSN32(Image.Arch) && !isMIPSN64(Image.Arch)) ||
      !mips::hasClassicProcedureMode(Image) || Low.AnalysisOnly ||
      !Low.hasCompleteLiftCoverage() ||
      !Low.UnsafeIndirectBranchAddresses.empty() ||
      Low.ModuleAnalysisRoots.size() > 1 ||
      Low.OrdinaryModuleAnalysisRoots.size() > 1)
    return {};

  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Regs = TRI.integerParamRegs(Image.abiFormat());
  using Slots = decltype(CalleeEntryRegisters::Unread);
  Slots All, Observed, Read;
  MIPSForwardedRegisters Direct;
  if (Regs.size() > All.size())
    return {};
  for (unsigned I = 0; I < Regs.size(); ++I)
    All.set(I);

  llvm::DenseMap<int, size_t> Index;
  size_t Entry = Low.Blocks.size();
  for (size_t I = 0; I < Low.Blocks.size(); ++I) {
    const auto &B = Low.Blocks[I];
    if (B.Id < 0 || !Index.try_emplace(B.Id, I).second)
      return {};
    if (B.StartAddr == Low.Entry) {
      if (Entry != Low.Blocks.size() || !B.Preds.empty() ||
          !B.ExceptionalPreds.empty())
        return {};
      Entry = I;
    }
  }
  if (Entry == Low.Blocks.size())
    return {};

  std::optional<llvm::DenseMap<const LowOp *, unsigned>> ImportReads;

  // A register can survive a call without being an argument to it. Keep
  // checking later reads, but only a read before any call proves a required
  // argument. Each (block, slot) visits each of these two states at most once.
  struct Visit {
    size_t Block;
    Slots Live;
    bool CrossedCall;
  };
  std::vector<Slots> Arrived(Low.Blocks.size()), AfterCall;
  llvm::SmallVector<Visit> Work;
  const auto Enqueue = [&](size_t I, Slots Live, bool CrossedCall) {
    if (CrossedCall && AfterCall.empty())
      AfterCall.resize(Low.Blocks.size());
    auto &Seen = CrossedCall ? AfterCall[I] : Arrived[I];
    Live &= ~Seen;
    if (Live.any()) {
      Seen |= Live;
      Work.push_back({I, Live, CrossedCall});
    }
  };
  Enqueue(Entry, All, false);
  while (!Work.empty()) {
    auto [IndexInFunc, Live, CrossedCall] = Work.pop_back_val();
    const LowBlock &B = Low.Blocks[IndexInFunc];
    if (B.InstructionBoundaries.empty() || !B.ExceptionalSuccs.empty() ||
        B.EndAddr <= B.StartAddr ||
        Image.hasBytePatchIn(B.StartAddr, B.EndAddr - B.StartAddr) ||
        llvm::any_of(B.InstructionBoundaries, [](const auto &I) {
          return I.Mode != InstructionMode::Default &&
                 I.Mode != InstructionMode::MIPSClassic;
        }))
      return {};
    for (const auto &Op : B.Ops) {
      if (Op.NumInputs > std::size(Op.Inputs))
        return {};
      if (Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs == 1 &&
          Op.Inputs[0].isTemp()) {
        if (!ImportReads)
          ImportReads = mipsImportedGPRCounts(Low, Image, OriginalSignature);
        if (auto It = ImportReads->find(&Op); It != ImportReads->end()) {
          for (unsigned K = 0; K < It->second; ++K)
            if (Live.test(K)) {
              Observed.set(K);
              Live.reset(K);
            }
          CrossedCall = true;
          continue;
        }
      }
      // A direct call can leave any of its inputs live. Check all later
      // uses, including calls on a different path, before offering a slot
      // for a separate proof. One target bounds the work per original body.
      if (Forwarded && !Image.IsRelocatable && Op.Opcode == NdOp::CALL &&
          Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
          Op.Inputs[0].Offset != Low.Entry &&
          (Direct.Slots.none() || Direct.Target == Op.Inputs[0].Offset)) {
        Direct.Target = Op.Inputs[0].Offset;
        Direct.Slots |= Live;
        CrossedCall = true;
        continue;
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INDIR_BR ||
          (Op.Opcode == NdOp::INTRINSIC &&
           !isMIPSRegisterPreservingGuard(Op, Image.Arch))) {
        // Implicit inputs can escape observation. They establish neither
        // an argument count nor the absence of an argument.
        Observed |= Live;
        Live.reset();
        break;
      }
      for (unsigned K = 0; K < Regs.size(); ++K) {
        if (!Live.test(K))
          continue;
        const auto R = Regs[K];
        const auto Overlaps = [&](const NdVar &V) {
          return V.isReg() && V.Size &&
                 (V.Offset <= R ? R - V.Offset < V.Size
                                : V.Offset - R < TRI.FullRegWidth);
        };
        for (unsigned J = 0; J < Op.NumInputs; ++J) {
          const auto &In = Op.Inputs[J];
          if (!Overlaps(In))
            continue;
          Observed.set(K);
          // A variadic prologue saves unused argument slots too. A store
          // alone does not require the caller to supply the register.
          if (Op.Opcode != NdOp::STORE && In.Offset == R &&
              In.Size == TRI.FullRegWidth) {
            if (!CrossedCall)
              Read.set(K);
            Live.reset(K);
          }
        }
        if (Overlaps(Op.Output)) {
          if (Op.Output.Offset != R || Op.Output.Size != TRI.FullRegWidth)
            Observed.set(K);
          Live.reset(K);
        }
      }
      if (Live.none())
        break;
    }
    if (Live.none())
      continue;
    const auto &Last = B.InstructionBoundaries.back();
    if (Last.Control == LowInstructionControl::Return && B.Succs.empty() &&
        !B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN)
      continue;
    const bool Branch = Last.Control == LowInstructionControl::Branch;
    const bool Conditional = hasLowInstructionControlFlag(
        Last.ControlFlags, LowInstructionControlFlag::Conditional);
    if ((!Branch && Last.Control != LowInstructionControl::None) ||
        B.Succs.size() != (Conditional ? 2u : 1u)) {
      Observed |= Live;
      continue;
    }
    for (const int Succ : B.Succs) {
      const auto It = Index.find(Succ);
      if (It == Index.end())
        return {};
      Enqueue(It->second, Live, CrossedCall);
    }
  }
  CalleeEntryRegisters Evidence;
  while (Evidence.ReadPrefix < Regs.size() && Read.test(Evidence.ReadPrefix))
    ++Evidence.ReadPrefix;
  Evidence.Unread = All & ~(Observed | Direct.Slots);
  if (Forwarded) {
    Direct.Slots &= ~Observed;
    *Forwarded = Direct;
  }
  return Evidence;
}

} // namespace neverd
