//===- MedVariadicARM.cpp - AAPCS variadic prologue -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The ARM AAPCS variadic prologue recognizer: the GP argument register
/// save area that abuts the entry stack pointer.
///
//===----------------------------------------------------------------------===//

#include "../MedABIPassDetail.h"
#include "../MedVariadicDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/ADT/STLExtras.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>

namespace neverd {
namespace {
// MSVC's printf stub saves all four words (including the named format)
// at SP-16..SP-4 and passes SP-12 as a va_list to a local _vfprintf_l.
// Prove the two transfers independently. Only plain word copies, including
// unescaped stack homes, can move the format and the anonymous arguments.
bool forwardsPrintArguments(const MedFunc &F, const BinaryImage &Image,
                            const MedCallInfo &Sink, bool Wrapper) {
  if (!F.CompleteLiftCoverage || F.AnalysisOnly || F.SkippedSSA ||
      !F.UnsafeIndirectBranchAddresses.empty() || F.Blocks.size() != 1 ||
      F.SourceParametersBound || F.SourceTypeHint || F.Params.size() != 4 ||
      Image.functionHasBytePatch(F.Entry))
    return false;
  const auto &B = F.Blocks.front();
  if (B.StartAddr != F.Entry || !B.Succs.empty() || !B.Phis.empty() ||
      !B.ExceptionalSuccs.empty() || Sink.BlockId != B.Id || Sink.OpIdx < 0 ||
      Sink.Args.size() != (Wrapper ? 4u : 5u))
    return false;
  constexpr int64_t Word = sizeof(uint32_t);
  constexpr int64_t FirstUnnamed = -3 * Word;
  enum class Origin { Other, Format, Second, Third, Fourth, List };
  const auto Entry = [&](uint64_t Reg) {
    if (Wrapper) {
      switch (Reg) {
      case armreg::R0:
        return Origin::Format;
      case armreg::R1:
        return Origin::Second;
      case armreg::R2:
        return Origin::Third;
      case armreg::R3:
        return Origin::Fourth;
      }
    } else {
      if (Reg == armreg::R1)
        return Origin::Format;
      if (Reg == armreg::R3)
        return Origin::List;
    }
    return Origin::Other;
  };
  MedDefSiteIndex Defs(F);
  MedValueMap<Origin> Values;
  std::map<int64_t, Origin> Homes;
  const auto Stack = [&](const MedVar &V) {
    return Defs.entryStackOffset(V, Arch::ARM, BinaryFormat::COFF, F.EntryKind);
  };
  const auto From = [&](const MedVar &V) {
    if (V.isConst())
      return Origin::Other;
    if (auto It = Values.find(medValueKey(V)); It != Values.end())
      return It->second;
    if ((V.Kind == MedVar::Reg && !V.SSAVer) || V.Kind == MedVar::Param)
      return Entry(V.RegOff);
    if (Wrapper && Stack(V) == FirstUnnamed)
      return Origin::List;
    return Origin::Other;
  };
  bool Passed = false;
  size_t Calls = 0;
  for (size_t I = 0; I < B.Ops.size(); ++I) {
    const auto &Op = B.Ops[I];
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op.IntrinsicOutputs.empty())
      return false;
    Origin Value = Origin::Other;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      if (Calls >= F.CallInfos.size())
        return false;
      const auto &Call = F.CallInfos[Calls++];
      if (Call.BlockId != B.Id || Call.OpIdx != static_cast<int>(I) ||
          Call.SourceCallHint || !Op.NumInputs || Op.IsTailCall ||
          (Op.Opcode == NdOp::INDIR_CALL) != Call.IsIndirect ||
          (Op.Inputs[0].isConst() &&
           Op.Inputs[0].ConstVal != Call.TargetAddr) ||
          (!Call.IsIndirect && !Op.Inputs[0].isConst()))
        return false;
      if (&Call == &Sink) {
        const size_t Format = Wrapper ? 1 : 2;
        for (size_t K = 0; K < Call.Args.size(); ++K)
          if (From(Call.Args[K]) != (K == Format ? Origin::Format
                                     : K + 1 == Call.Args.size()
                                         ? Origin::List
                                         : Origin::Other))
            return false;
        if (Wrapper && (Homes[FirstUnnamed] != Origin::Second ||
                        Homes[FirstUnnamed + Word] != Origin::Third ||
                        Homes[-Word] != Origin::Fourth))
          return false;
        Passed = true;
      } else {
        // The only other call obtains stdout or the CRT option word.
        if (Passed || !llvm::all_of(Call.Args, [](const MedVar &V) {
              return V.isConst();
            }))
          return false;
        if (Wrapper) {
          const auto *Import = Image.findImportAt(Call.TargetAddr);
          if (!Import || !coff_loader::isUCRTStdioProvider(Import->Module) ||
              Import->Name != "__acrt_iob_func")
            return false;
        } else if (Call.IsIndirect || !Call.Args.empty())
          return false;
      }
    } else if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
      const auto At = Stack(Op.Inputs[0]);
      if (!At || *At >= 0 || *At % Word || Op.Inputs[1].Size != Word)
        return false;
      Homes[*At] = From(Op.Inputs[1]);
    } else if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1) {
      if (const auto At = Stack(Op.Inputs[0])) {
        if (*At >= 0 || *At % Word || Op.Output.Size != Word)
          return false;
        Value = Homes[*At];
      } else if (From(Op.Inputs[0]) != Origin::Other)
        return false;
    } else if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
               Op.Inputs[0].Size == Word && Op.Output.Size == Word) {
      Value = From(Op.Inputs[0]);
    } else {
      for (unsigned K = 0; K < Op.NumInputs; ++K)
        if (From(Op.Inputs[K]) != Origin::Other)
          return false;
    }
    if (Op.Output.Size) {
      if (Value == Origin::Other && Wrapper && Stack(Op.Output) == FirstUnnamed)
        Value = Origin::List;
      Values[medValueKey(Op.Output)] = Value;
    }
  }
  return Passed && Calls == F.CallInfos.size();
}
} // namespace

std::optional<MedVar> armJoinedVariadicDoubleword(const AbiCallContext &C) {
  constexpr unsigned Word = sizeof(uint32_t);
  if (C.TheArch != Arch::ARM || C.Layout.CallStackBase ||
      C.Layout.SlotBytes != Word || !C.Blocks || !C.Blocks->unique() ||
      C.CallIdx < 0 || static_cast<size_t>(C.CallIdx) >= C.Blk.Ops.size())
    return std::nullopt;

  // A shared call may consume either a VSTR or an STRD. Require the same
  // complete outgoing slot on every path. This proves storage only: a
  // later store through another pointer may change the bytes before use.
  std::optional<MedVar> SP;
  bool Wide = false, Pair = false;
  size_t Work = limits::kMaxCallSetupStackProofWork;
  auto Visit = [&](auto &&Self, const MedBlock &B, size_t End,
                   int Depth) -> bool {
    if (!Work || Depth >= limits::kCallArgStoreAddressDepth ||
        !B.ExceptionalPreds.empty())
      return false;
    --Work;
    const auto &Roots = C.Func.ModuleAnalysisRoots;
    const auto Root = Roots.lower_bound(B.StartAddr);
    if (Root != Roots.end() && (*Root == B.StartAddr || *Root < B.EndAddr))
      return false;
    bool Upper = false;
    while (End) {
      if (!Work)
        return false;
      --Work;
      const auto &Op = B.Ops[--End];
      if (endsCallStackSetup(Op) ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
          Op.Opcode == NdOp::ATOMIC_CMPXCHG ||
          (Op.Output.Kind == MedVar::Reg &&
           Op.Output.RegOff == C.TRI.StackPointer))
        return false;
      if (Op.Opcode != NdOp::STORE)
        continue;
      if (Op.NumInputs != 2 ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
      const auto &Address = Op.Inputs[0];
      const auto &Value = Op.Inputs[1];
      const auto Offset = C.CallStackOffset(Address);
      if (!Offset || *Offset >= 2 * Word || *Offset < 0)
        continue;
      if (isIncomingRegisterSave(C.TRI, C.Format, Value, &C.Func))
        return false;
      if (*Offset == Word && Value.Size == Word && !Upper) {
        Upper = true;
        continue;
      }
      if (*Offset || Address.Kind != MedVar::Reg || Address.Size != Word ||
          Address.RegOff != C.TRI.StackPointer || (SP && *SP != Address) ||
          Value.Size != (Upper ? Word : 2 * Word))
        return false;
      SP = Address;
      Pair |= Upper;
      Wide |= !Upper;
      return true;
    }
    if (Upper || B.Preds.empty() || B.isFunctionEntry(C.Func.Entry))
      return false;
    for (int Id : B.Preds) {
      const MedBlock *Pred = C.Blocks->first(Id);
      if (!Pred || Pred->Succs.size() > Work ||
          llvm::count(Pred->Succs, B.Id) != 1)
        return false;
      Work -= Pred->Succs.size();
      if (!Self(Self, *Pred, Pred->Ops.size(), Depth + 1))
        return false;
    }
    return true;
  };
  return Visit(Visit, C.Blk, C.CallIdx, 0) && Wide && Pair ? SP : std::nullopt;
}

std::set<va_t> armPrintfForwarders(llvm::ArrayRef<MedFunc> Funcs,
                                   const BinaryImage &Image) {
  std::set<va_t> Helpers, Wrappers;
  for (const auto &F : Funcs) {
    if (F.CallInfos.empty() || F.Blocks.size() != 1)
      continue;
    const auto &Call = F.CallInfos.back();
    if (Call.TargetName != "__stdio_common_vfprintf")
      continue;
    const auto *Import = Image.findImportAt(Call.TargetAddr);
    if (Import && Import->Name == Call.TargetName &&
        coff_loader::isUCRTStdioProvider(Import->Module) &&
        forwardsPrintArguments(F, Image, Call, false))
      Helpers.insert(F.Entry);
  }
  if (!Helpers.empty())
    for (const auto &F : Funcs) {
      if (!F.IsVariadic || F.VariadicFirstRegister != 0 || F.CallInfos.empty())
        continue;
      const auto &Call = F.CallInfos.back();
      if (!Call.IsIndirect && Helpers.contains(Call.TargetAddr) &&
          forwardsPrintArguments(F, Image, Call, true))
        Wrappers.insert(F.Entry);
    }
  return Wrappers;
}

namespace med_variadic_detail {

/// R0-R3 spilled with R3 just below the entry stack pointer.
bool hasAAPCS32VariadicPrologue(VariadicScan &S) {
  const MedFunc &Func = S.Func;
  const TargetRegInfo &TRI = S.TRI;
  bool Marked = false;
  // ARM32 (softfp) has no FP save area: the GP argument registers are spilled
  // to a save area abutting the entry SP so va_arg walks them then the
  // incoming stack arguments contiguously.  The AAPCS save area is laid out
  // so the LAST parameter register (r3) sits in the slot just below the entry
  // SP (entry_sp - slot), making r0..r3 contiguous with the overflow area at
  // [entry_sp + 0].  Requiring specifically the *last* parameter register
  // there — not just any — distinguishes a real save area from an ordinary
  // -O0 callee that happens to spill its FIRST argument register (r0) into
  // the top frame slot (r0 at entry_sp-slot, r3 at the bottom), which is the
  // reverse order and must NOT be read as variadic (else its incoming stack
  // arguments are dropped; see OptStress312).
  const int LastArgIdx = static_cast<int>(TRI.IntParamRegs.size()) - 1;
  bool AbutsEntry = false;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops)
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          Op.Inputs[1].Kind == MedVar::Reg && Op.Inputs[1].SSAVer == 0 &&
          LastArgIdx >= 0 && TRI.regToArgIdx(Op.Inputs[1].RegOff) == LastArgIdx)
        if (auto D = entrySpDelta(S, Op.Inputs[0], 0))
          if (*D == -TRI.PointerSize)
            AbutsEntry = true;
  Marked = AbutsEntry && countParamRegSpills(Func, TRI.IntParamRegs) >= 2;
  return Marked;
}

/// The integer argument register the AAPCS32 save area starts at: the
/// prologue spills each argument register from the first unnamed one through
/// r3, r3 just below the entry stack pointer, so va_arg walks on into the
/// incoming stack arguments.  The registers before it carry named
/// parameters.
std::optional<int> aapcs32FirstVariadicRegister(VariadicScan &S) {
  return firstSavedArgumentRegister(S,
                                    -static_cast<int64_t>(S.TRI.PointerSize));
}

} // namespace med_variadic_detail
} // namespace neverd
