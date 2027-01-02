//===- MedABIPass.cpp - ABI analysis pass for MedIR ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// MedIR ABI recovery pass (calling conventions, arguments).
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedABIPass.h"

#include "../../../loader/AArch64LinuxKallsyms.h"
#include "../../../safety/StackSlotFlow.h"
#include "../../X86/VariadicTail.h"
#include "../ARM/WindowsGuardCheck.h"
#include "../X86/I386RegisterSetup.h"
#include "AArch64/CallOutputWords.h"
#include "MedABIPassDetail.h"
#include "MedStackDeltaCache.h"
#include "MedVariadicDetail.h"
#include "Win64WideFormat.h"
#include "X86/PushedCallWords.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/ir/intrinsics/X86/X64Syscall.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/AArch64/AArch64LinuxCallbacks.h"
#include "neverd/ir/med/IndirectCallSlot.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedCallClobber.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedGoResults.h"
#include "neverd/ir/med/MedOwnFramePlaces.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedReturnArguments.h"
#include "neverd/ir/med/MedScalarShapes.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/ReadUnknownArgument.h"
#include "neverd/ir/med/X86/I386PicAddress.h"
#include "neverd/ir/med/X86/Win64CallStackInput.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86LinuxFormat.h"
#include "neverd/ir/med/X86/X86RegistrationCall.h"
#include "neverd/ir/med/X86/X86RegistrationSEHCall.h"
#include "neverd/ir/med/X86/X86RegistrationSEHJump.h"
#include "neverd/ir/med/X86/X86RegistrationSEHLocalUnwind.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/ObjC/ObjCCallHints.h"
#include "neverd/loader/ObjC/ObjCFormattedCalls.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
namespace neverd {

namespace {
using EntrySpKey = std::tuple<uint8_t, int, int, uint64_t, uint16_t>;

/// In a call of visit(cond ? &table[i] : nullptr, ...), a trailing
/// register can hold the index on one edge and an unbound entry value on
/// the other. Require both joins at this call and pair their incoming
/// values by edge. A forwarded parameter or a separately prepared argument
/// still owns its position.
bool optionalTableIndex(const MedFunc &Func, const MedBlock &Block,
                        MedDefSiteIndex &Defs, uint64_t Reg,
                        llvm::ArrayRef<MedVar> Args) {
  if (Args.size() < 2 || Block.Preds.size() != 2 || Block.isRuntimeEntry() ||
      Block.Preds.front() == Block.Preds.back() ||
      llvm::any_of(Func.Params,
                   [&](const MedVar &P) { return P.RegOff == Reg; }))
    return false;
  const auto Incoming = [&](const MedVar &V, int Pred) -> const MedVar * {
    const auto Site = Defs.find(V);
    if (Site.Ambiguous || Site.Block != &Block || !Site.Phi ||
        Site.Phi->ExceptionalEntry || Site.Phi->Args.size() != 2)
      return nullptr;
    for (const auto &[From, Value] : Site.Phi->Args)
      if (From == Pred)
        return &Value;
    return nullptr;
  };
  int Empty = Block.Preds.front(), Indexed = Block.Preds.back();
  const auto Unset = [&](int Pred) {
    const auto *V = Incoming(Args.back(), Pred);
    return V && V->Kind == MedVar::Reg && V->RegOff == Reg && V->SSAVer < 0;
  };
  if (!Unset(Empty))
    std::swap(Empty, Indexed);
  const auto *Index = Incoming(Args.back(), Indexed);
  if (!Unset(Empty) || !Index || Index->Kind != MedVar::Reg ||
      Index->RegOff != Reg || Index->SSAVer < 0)
    return false;
  const auto Producer = [&](const MedVar &V) -> const MedOp * {
    const auto Site = Defs.find(V);
    return !Site.Ambiguous && Site.Block && Site.Block->Id == Indexed ? Site.Op
                                                                      : nullptr;
  };
  if (!Producer(*Index))
    return false;
  for (const auto &Arg : Args.drop_back()) {
    const auto *Null = Incoming(Arg, Empty);
    const auto *Value = Incoming(Arg, Indexed);
    if (!Null || !Null->isConst() || Null->ConstVal || !Value)
      continue;
    const auto *Sum = Producer(*Value);
    if (Sum && Sum->Opcode == NdOp::COPY && Sum->NumInputs == 1)
      Sum = Producer(Sum->Inputs[0]);
    if (!Sum || Sum->Opcode != NdOp::INT_ADD || Sum->NumInputs != 2 ||
        !Sum->Inputs[0].isConst() ||
        !isAddressProvenance(Sum->Inputs[0].Provenance))
      continue;
    const auto &Offset = Sum->Inputs[1];
    if (Offset == *Index)
      return true;
    const auto *Scale = Producer(Offset);
    if (Scale && Scale->Opcode == NdOp::INT_MULT && Scale->NumInputs == 2 &&
        Scale->Inputs[0] == *Index && Scale->Inputs[1].isConst())
      return true;
  }
  return false;
}

// A partial PHI does not invalidate a later, independently prepared
// argument. For a kernel dispatch, distinguish actual setup from the
// scratch words used to select the method and prepare its operands.
// Only inspect the local SSA producers; do not follow PHIs or calls.
bool dispatchScratch(MedDefSiteIndex &Defs, const MedVar &Word,
                     const MedVar &Base, llvm::ArrayRef<MedVar> Prefix,
                     const MedBlock *Pred) {
  if (Word.isConst())
    return false;
  const auto Producer = [&](const MedVar &V) -> const MedOp * {
    const auto Site = Defs.find(V);
    return Site.Ambiguous ? nullptr : Site.Op;
  };
  if (Word == Base)
    return true;
  // A scaled index into an array of methods.
  if (const auto *Scale = Producer(Base);
      Scale && Scale->Opcode == NdOp::INT_MULT && Scale->NumInputs == 2 &&
      Scale->Inputs[0] == Word && Scale->Inputs[1].isConst())
    return true;
  for (const auto &Arg : Prefix) {
    const auto *Op = Producer(Arg);
    if (!Op)
      continue;
    if (Op->Opcode == NdOp::INT_SUB && Op->NumInputs == 2 &&
        Op->Inputs[1] == Word)
      return true;
    if (Op->Opcode == NdOp::SELECT && Op->NumInputs == 3 &&
        (Op->Inputs[1] == Word || Op->Inputs[2] == Word))
      return true;
  }
  // The bypass edge tests the whole register or its low view.
  if (!Pred || Pred->Ops.empty())
    return false;
  const auto &Branch = Pred->Ops.back();
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2)
    return false;
  const auto *Test = Producer(Branch.Inputs[1]);
  if (!Test ||
      (Test->Opcode != NdOp::INT_EQUAL && Test->Opcode != NdOp::INT_NOTEQUAL) ||
      Test->NumInputs != 2 || !Test->Inputs[1].isConst() ||
      Test->Inputs[1].ConstVal)
    return false;
  if (Test->Inputs[0] == Word)
    return true;
  const auto *View = Producer(Test->Inputs[0]);
  return View && View->Opcode == NdOp::SUBBYTES && View->NumInputs == 2 &&
         View->Inputs[0] == Word && View->Inputs[1].isConst() &&
         !View->Inputs[1].ConstVal;
}

bool reloadsWriter(const MedOp &Op, const MedBlock &B, const MedVar &Slot,
                   MedDefSiteIndex &Defs) {
  if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs != 1)
    return false;
  const auto Target = Defs.find(Op.Inputs[0]);
  return !Target.Ambiguous && Target.Block == &B && Target.Op &&
         Target.Op->Opcode == NdOp::LOAD && Target.Op->Output.Size == 8 &&
         Target.Op->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Target.Op->MemoryOrdering == NdMemoryOrdering::None &&
         Target.Op->Inputs[0] == Slot;
}

// arch/x86/kernel/module.c stores memcpy or text_poke in one private
// word before the relocation loop. Both take (loc, &val, bytes). Bind
// only this word, not other uses of the same numbers or other callbacks.
std::optional<MedVar> relocationWriterSlot(const BinaryImage &Image, MedFunc &F,
                                           MedStackDeltaCache &Stack) {
  if (!Image.LoadsAtLinkAddress || Image.IsRelocatable || F.SkippedSSA ||
      !F.CompleteLiftCoverage || F.SourceTypeHint || F.Blocks.empty() ||
      F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() || !isLinuxKernelTypeImage(Image) ||
      Image.functionHasBytePatch(F.Entry) ||
      Image.statedFunctionNameAt(F.Entry) != "apply_relocate_add")
    return std::nullopt;
  MedOp *Initial = nullptr;
  for (auto &Op : F.Blocks.front().Ops) {
    if (Op.Dead || Op.Opcode != NdOp::STORE ||
        Op.Inputs[0].Kind != MedVar::Reg ||
        Op.Inputs[0].RegOff != x86reg::RSP || !Op.Inputs[1].isConst() ||
        Op.Inputs[1].Size != 8)
      continue;
    const auto Name = Image.statedFunctionNameAt(Op.Inputs[1].ConstVal);
    if (Name == "memcpy" || Name == "__memcpy") {
      Initial = &Op;
      break;
    }
  }
  if (!Initial)
    return std::nullopt;
  const auto Slot = Initial->Inputs[0];
  const auto Offset = Stack.query(Slot);
  if (!Offset || *Offset > -8 || *Offset < -limits::kMaxFrameSize)
    return std::nullopt;
  MedOp *Alternate = nullptr;
  bool Used = false;
  for (auto &B : F.Blocks) {
    if ((B.Preds.empty() && &B != &F.Blocks.front()) ||
        !B.ExceptionalPreds.empty())
      return std::nullopt;
    for (auto &Op : B.Ops) {
      if (Op.Dead || Op.Opcode == NdOp::LOAD)
        continue;
      if (Op.Opcode != NdOp::STORE) {
        Used |= reloadsWriter(Op, B, Slot, Stack.definitions());
        if (Op.Opcode == NdOp::INTRINSIC ||
            opcodeSupportsMemoryAddressSpace(Op.Opcode))
          return std::nullopt;
        continue;
      }
      const auto At = Stack.query(Op.Inputs[0]);
      if (!At)
        return std::nullopt;
      auto &V = Op.Inputs[1];
      if (*At >= *Offset + 8 || *At <= *Offset - V.Size)
        continue;
      if (Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.Inputs[0] != Slot || !V.isConst() || V.Size != 8 ||
          (V.Provenance != ConstantAddressProvenance::Unknown &&
           V.Provenance != ConstantAddressProvenance::CodeAddress) ||
          Image.functionHasBytePatch(V.ConstVal))
        return std::nullopt;
      if (&Op == Initial)
        continue;
      if (Alternate || Image.statedFunctionNameAt(V.ConstVal) != "text_poke")
        return std::nullopt;
      Alternate = &Op;
    }
  }
  if (!Alternate || !Used)
    return std::nullopt;
  Initial->Inputs[1].Provenance = Alternate->Inputs[1].Provenance =
      ConstantAddressProvenance::CodeAddress;
  return Slot;
}

// A call through an i386 dispatch thunk normally has no register summary.
// Only bind an explicit regparm prefix ending at the dispatch register
// (or filling the bank). The ordinary stack scan still owns the suffix.
llvm::SmallVector<MedVar, 3>
i386DispatchArguments(const BinaryImage &Image, const MedFunc &F,
                      const MedBlock &B, size_t Index,
                      MedStackDeltaCache &Stack, const MedBlockIdIndex &Blocks,
                      llvm::ArrayRef<uint64_t> Registers, bool HasStackArgs) {
  const auto &Call = B.Ops[Index];
  if (F.SkippedSSA || !F.CompleteLiftCoverage || F.FrameSize <= 0 ||
      Call.IsTailCall || Call.NumInputs != 1 || Call.Inputs[0].isConst() ||
      Registers.size() != 3 || Image.functionHasBytePatch(F.Entry))
    return {};
  const auto Target = x86LinuxDispatchRegister(Image, Call);
  if (!Target)
    return {};
  const auto Prefix =
      Registers.take_until([&](uint64_t R) { return R == *Target; });
  if (Prefix.empty())
    return {};

  const auto &Method = Call.Inputs[0];
  const auto NonNullEdge = [&](const MedBlock &Guard) {
    const auto &Jump = Guard.Ops.back();
    if (Jump.Opcode != NdOp::COND_BR || !Jump.Inputs[0].isConst())
      return false;
    const auto Test = Stack.definitions().find(Jump.Inputs[1]);
    const bool Taken = Jump.Inputs[0].ConstVal == B.StartAddr;
    return !Test.Ambiguous && Test.Op && Test.Block == &Guard &&
           Test.Op->Opcode == (Taken ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL) &&
           Test.Op->Inputs[0] == Method && Test.Op->Inputs[1].isConst() &&
           !Test.Op->Inputs[1].ConstVal;
  };

  // EDX is the dispatch, not a second argument. On the non-null edge
  // require a fresh, full EAX copy of the incoming first parameter. The
  // checked pointer itself, an address calculation or a leftover word
  // from the load block does not establish an argument.
  if (Prefix.size() == 1) {
    if (HasStackArgs || Index != 1 || B.Preds.size() != 1 ||
        !B.ExceptionalPreds.empty())
      return {};
    const auto &Setup = B.Ops.front();
    auto &Defs = Stack.definitions();
    if (Setup.Dead || Setup.Opcode != NdOp::COPY || Setup.OriginSeq < 0 ||
        Setup.Addr != B.StartAddr || Setup.Addr >= Call.Addr ||
        Setup.Output.Kind != MedVar::Reg || Setup.Output.Size != 4 ||
        Setup.Output.RegOff != Prefix.front() || Setup.Inputs[0].Size != 4 ||
        !isEntryValueOf(F, Setup.Inputs[0], Prefix.front(), Defs))
      return {};
    const auto Load = Defs.find(Method);
    if (Load.Ambiguous || !Load.Op || Load.Op->Opcode != NdOp::LOAD ||
        Load.Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Method.Size != 4 || Load.Block->Id != B.Preds.front() ||
        !NonNullEdge(*Load.Block))
      return {};
    return {Setup.Output};
  }

  // A by-value record can exhaust the bank after EAX. On its checked
  // dispatch edge, EDX receives the original argument before EAX takes
  // a distinct word of the record. ECX itself remains the call target.
  const auto StackWord = [](const MedVar &V) {
    return V.Kind == MedVar::Param && V.Size == 4 && V.RegOff == kNoParamReg;
  };
  if (Prefix.size() == 2 && StackWord(Method) && F.ExactRegisterParameters &&
      F.I386Regparm == 1 && !HasStackArgs && Index >= 2 &&
      B.Preds.size() == 1 && B.ExceptionalPreds.empty() && Blocks.unique()) {
    const auto *Guard = Blocks.first(B.Preds.front());
    const auto &Forward = B.Ops[Index - 2];
    const auto &Context = B.Ops[Index - 1];
    const auto CopyTo = [](const MedOp &Op, uint64_t R) {
      return !Op.Dead && Op.Opcode == NdOp::COPY && Op.OriginSeq >= 0 &&
             Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == R &&
             Op.Output.Size == 4 && Op.Inputs[0].Size == 4;
    };
    if (Guard && !Guard->Ops.empty() && CopyTo(Forward, Prefix[1]) &&
        CopyTo(Context, Prefix[0]) && Forward.Addr < Context.Addr &&
        Context.Addr < Call.Addr && StackWord(Context.Inputs[0]) &&
        Context.Inputs[0] != Method &&
        isEntryValueOf(F, Forward.Inputs[0], Prefix[0], Stack.definitions()) &&
        NonNullEdge(*Guard))
      return {Context.Output, Forward.Output};
  }

  // A prepared prefix with a pointer into the current frame can describe
  // an output. Losing the address would leave only its initial value.
  llvm::SmallVector<MedVar, 3> Values(Prefix.size());
  unsigned Missing = Prefix.size();
  bool Frame = false;
  for (size_t J = Index;
       J > 0 && Index - J < limits::kMaxCallSetupStackProofWork;) {
    const auto &Prev = B.Ops[--J];
    if (Prev.Opcode == NdOp::CALL || Prev.Opcode == NdOp::INDIR_CALL ||
        Prev.Opcode == NdOp::INTRINSIC)
      return {};
    for (const auto &[I, R] : llvm::enumerate(Prefix)) {
      if (Values[I].Size)
        continue;
      const auto &V = Prev.Output;
      if (V.Kind == MedVar::Reg && V.Size && V.RegOff == R) {
        // A later CL read can synchronize a low-byte view immediately
        // after the ECX setup. Skip only a proved view of the same word;
        // the scan still has to reach the actual COPY and frame address.
        if (V.Size < 4 && Prev.Opcode == NdOp::SUBBYTES && Prev.OriginSeq < 0 &&
            argRegSourceValueInBlock(B, static_cast<int>(J),
                                     getTargetRegInfo(Arch::X86),
                                     IntegerArgumentLayout{Registers})
                    .Size == 4)
          continue;
        // Merging a partial write into its parent can also produce a
        // full-width COPY. It is not an explicit argument setup.
        if (V.Size != 4 || Prev.Opcode != NdOp::COPY || Prev.OriginSeq < 0 ||
            Prev.NumInputs != 1 || Prev.Inputs[0] == V)
          return {};
        if (auto At = Stack.query(V); At && *At >= -F.FrameSize && *At < 0)
          Frame = true;
        Values[I] = V;
        --Missing;
        continue;
      }
      // An intermediate consumed by argument setup may just be scratch.
      for (unsigned K = 0; K < Prev.NumInputs; ++K)
        if (Prev.Inputs[K].Kind == MedVar::Reg && Prev.Inputs[K].RegOff == R)
          return {};
    }
    if (!Missing)
      break;
  }
  if (Missing || !Frame)
    return {};
  return Values;
}

/// The local low store may overlay a complete incoming word, even where
/// a may-alias write prevents forwarding its old value. Recover the storage
/// only. A null address marks a call whose private SP effects are unknown.
using OverlaySlots = std::map<int64_t, const MedVar *>;
OverlaySlots kernelStackOverlays(AbiCallContext C, int Words,
                                 const std::set<va_t> *Leaves) {
  const size_t Count = C.CallIdx;
  if (C.Blk.Preds.empty() || Count >= limits::kMaxCallSetupStackProofWork)
    return {};
  const int64_t Word = C.Layout.SlotBytes;
  const int64_t Base = C.Layout.CallStackBase;
  OverlaySlots Slots;
  bool Barrier = false, Opaque = false;
  for (size_t I = 0; I < Count; ++I) {
    const auto &Op = C.Blk.Ops[I];
    if (Op.Output.Kind == MedVar::Reg &&
        Op.Output.RegOff == C.TRI.StackPointer) {
      auto Depth = C.CallStackOffset(Op.Output);
      if (!Depth || *Depth > 0)
        return {};
    }
    if (endsCallStackSetup(Op) || Op.MemoryOrdering != NdMemoryOrdering::None ||
        safety::detail::isAtomicMemoryAccess(Op.Opcode)) {
      Opaque |= Op.Opcode != NdOp::CALL || !Op.NumInputs ||
                !Op.Inputs[0].isConst() || !Leaves ||
                !Leaves->contains(Op.Inputs[0].ConstVal);
    } else if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
               Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (auto Offset = C.CallStackOffset(Op.Inputs[0])) {
        if (*Offset >= Base && *Offset < Base + Words * Word &&
            (*Offset - Base) % Word == 0 && Op.Inputs[1].Size < Word)
          Slots[*Offset] = &Op.Inputs[0];
        continue;
      }
    } else {
      continue;
    }
    if (!Barrier) {
      C.CallIdx = I;
      Barrier = true;
    }
  }
  if (!Barrier || Slots.empty())
    return {};
  // Reuse the all-path, equal-width proof just before the first barrier.
  C.MaxArgs = Words;
  size_t Work = limits::kMaxCallSetupStackProofWork - Count;
  CallSetupStackJoins Prior;
  const auto Values = callSetupStackStores(C, &Prior, &Work);
  std::erase_if(Slots, [&](const auto &Item) {
    if (auto V = Values.find(Item.first); V != Values.end())
      return V->second.Size != Word;
    auto J = Prior.Slots.find(Item.first);
    return J == Prior.Slots.end() || Prior.Nodes[J->second].Bytes != Word;
  });
  if (Opaque)
    for (auto &[Offset, Address] : Slots)
      Address = nullptr;
  return Slots;
}

// Read one unchanged, NUL-terminated candidate format.
std::optional<std::vector<uint16_t>>
formatText(const BinaryImage &Img, va_t Address, bool SingleWord,
           bool PlainInitialText, const RelocationSymbolIndex *KernelSymbols) {
  const Segment *Seg = Img.getSegmentFor(Address);
  const Section *Sec = Img.getSectionFor(Address);
  const bool Raw = Img.Format == BinaryFormat::Raw;
  if (!Address || !Seg || !Seg->isReadable())
    return std::nullopt;
  uint64_t Limit =
      limits::loader::kObjCFormattedCallsObjcFormatArgumentTypesFormatSizeLimit;
  const auto *Kernel = Img.AArch64LinuxKernel.get();
  if (Kernel && Address >= Kernel->ReadOnlyData.first &&
      Address < Kernel->ReadOnlyData.second) {
    // Early flat and EFI kernels map code and data together as RWX.
    // The paired linker bounds, not the mapping, prove the format extent.
    Limit = std::min(Limit, linux_arm64::constantDataBytes(*Kernel, Address));
  } else if (KernelSymbols && Sec && Sec->Name == ".rodata" &&
             !Sec->isExecutable() && !Seg->isWritable()) {
    // A writable .rodata in a read-only load also contains boot-writable
    // objects. Only accept complete literals before the mutable interval.
    if (Sec->isWritable()) {
      const auto [Start, End] = KernelSymbols->kernelLogData();
      if (Start != Sec->VA || Address >= End || End - Start > Sec->Size)
        return std::nullopt;
      Limit = std::min(Limit, End - Address);
    }
    Limit = std::min(Limit, Sec->Size - (Address - Sec->VA));
  } else if (PlainInitialText) {
    if (!Sec || !Sec->isWritable() || Sec->isExecutable())
      return std::nullopt;
    Limit = std::min(Limit, Sec->Size - (Address - Sec->VA));
  } else if (Seg->isWritable() || (Sec && Sec->isWritable())) {
    return std::nullopt;
  } else if (!Raw && Img.isCodeAddress(Address)) {
    // An EFI Image can place format strings inside its executable section.
    // Read only the part of the proven data object at and after the format.
    const auto Data = Img.AArch64LinuxKernel
                          ? Img.AArch64LinuxKernel->embeddedDataAt(Address)
                          : std::nullopt;
    if (!Data)
      return std::nullopt;
    Limit = std::min(Limit, Data->second - (Address - Data->first));
  }
  const bool WindowsWords =
      SingleWord && Img.abiFormat() == BinaryFormat::COFF &&
      (Img.Arch == Arch::X64 || Img.Arch == Arch::AArch64);
  if (WindowsWords) {
    // A literal and its terminator must fit in the same immutable range.
    if (!Sec || !Sec->isReadable() || Sec->isExecutable() || Sec->IsImageHeader)
      return std::nullopt;
    Limit = std::min({Limit, Seg->Size - (Address - Seg->VA),
                      Sec->Size - (Address - Sec->VA)});
  }
  std::vector<uint16_t> Units;
  for (;;) {
    if (Units.size() >= Limit || Address > InvalidVA - Units.size())
      return std::nullopt;
    const uint8_t *Byte = Img.readVA(Address + Units.size(), 1);
    if (!Byte)
      return std::nullopt;
    if (!*Byte)
      break;
    const bool Text = *Byte >= 0x20
                          ? *Byte != 0x7F && (!Raw || *Byte < 0x80)
                          : *Byte == '\t' || *Byte == '\n' || *Byte == '\r' ||
                                (Units.empty() && *Byte == 1);
    if (!Text)
      return std::nullopt;
    Units.push_back(*Byte);
  }
  if (Units.empty() || ((Kernel || SingleWord || KernelSymbols) &&
                        Img.hasBytePatchIn(Address, Units.size() + 1)))
    return std::nullopt;
  if (WindowsWords && Img.Arch == Arch::AArch64 &&
      (Address < sizeof(va_t) || Address >= InvalidVA - Units.size() ||
       hasRelocationProvenanceIn(Img, Address - sizeof(va_t) + 1,
                                 Address + Units.size() + 1)))
    return std::nullopt;
  return Units;
}

/// The integer arguments the printf format at \p Address names, when the
/// image holds it as text the program cannot change; nullopt for any other
/// format, or one naming a floating argument, which the vector registers
/// carry.  A kernel log level (KERN_SOH and its level) may lead the text.
/// A raw image maps its text and data alike in one executable section;
/// there the format is ASCII text alone.
std::optional<size_t>
formatIntegerArguments(const BinaryImage &Img, va_t Address,
                       bool SingleWord = false, bool PlainInitialText = false,
                       const RelocationSymbolIndex *KernelSymbols = nullptr,
                       const X86LinuxPatchSites::Logger *Logger = nullptr,
                       uint64_t *PointerMask = nullptr) {
  if (x86LinuxNullMessage(Logger, Address)) {
    if (PointerMask)
      *PointerMask = 0;
    return 0;
  }
  const auto Text =
      formatText(Img, Address, SingleWord, PlainInitialText, KernelSymbols);
  if (!Text)
    return std::nullopt;
  const auto &Units = *Text;
  // Writable storage is never evidence of a fixed arity. Only recognize
  // initial text with no directive to rule out a known required argument
  // when classifying an already absent register.
  if (PlainInitialText) {
    if (llvm::is_contained(Units, '%'))
      return std::nullopt;
    return 0;
  }
  const auto Types =
      Logger
          ? linuxFormatArgumentTypes(Units, Img.getPointerSize(), Logger->Scan)
          : objcFormatArgumentTypes(Units,
                                    SourceCallTypeHint::FormatSyntax::Printf);
  if (!Types)
    return std::nullopt;
  // A cdecl kernel logger is bound in physical stack words. Count both
  // halves of a long long, including when indexing a subsequent pointer.
  // Register wrappers still require a single word per argument.
  const bool Cdecl = SingleWord && Logger && Img.Arch == Arch::X86;
  size_t Count = 0;
  uint64_t Mask = 0;
  for (const TypeRef &Type : *Types) {
    if (!Type || Type->Kind == NdTypeKind::Float)
      return std::nullopt;
    if (Type->Kind == NdTypeKind::Ptr) {
      if (PointerMask && Logger && Logger->FixedCount + Count < 64)
        Mask |= uint64_t{1} << (Logger->FixedCount + Count);
    } else if (SingleWord) {
      if (Type->Kind != NdTypeKind::Int || !Type->Size)
        return std::nullopt;
      if (Cdecl && Type->Size == 8)
        ++Count;
      else if (Type->Size > sizeof(uint32_t))
        return std::nullopt;
    }
    ++Count;
  }
  // A join can agree on the arity but not on the type of each word.
  if (PointerMask && Logger && Logger->FixedCount + Count <= 64)
    *PointerMask &= Mask;
  return Count;
}

// Only an unmodified, named kernel interface can supply an additional
// contract for a runtime format. Keep unknown and mixed-path operands.
bool forwardsLinuxVaList(llvm::ArrayRef<MedVar> Words,
                         llvm::ArrayRef<int64_t> Offsets, const MedVar &List,
                         int64_t SP, MedStackDeltaCache &Stack) {
  // A terminal logger can consume &args at the call SP. The three
  // va_start stores are not outgoing arguments. Require the offset of
  // the first anonymous GPR, entry SP + 8 and a disjoint, aligned save
  // area for all six GPRs. Keep all stores for va_list recovery.
  if (SP > -72 || Words.size() != 3 || Offsets[0] != 0 || Offsets[1] != 8 ||
      Offsets[2] != 16 || Words[0].Size != 4 || !Words[0].isConst() ||
      Words[0].ConstVal != 8 || Words[1].Size != 8 || Words[2].Size != 8 ||
      List.Size != 8 || Stack.query(List) != SP || Stack.query(Words[1]) != 8)
    return false;
  const auto Save = Stack.query(Words[2]);
  return Save && *Save <= -48 && *Save >= SP + 24 && *Save % 8 == 0;
}

// The kernel's netdev allocator passes its const name template as a
// runtime sscanf format. It accepts one "%d" and no other '%'. Validate
// all three guards, including the edge reaching each inlined scan; a
// spill of the callee's other anonymous registers proves no destinations.
bool singleNameConversion(const BinaryImage &Image, const MedFunc &F,
                          const MedBlock &Scan, llvm::ArrayRef<MedVar> Args,
                          const MedBlockIdIndex &Blocks,
                          MedStackDeltaCache &Stack) {
  if (Args.size() < 3 || F.SkippedSSA || !F.CompleteLiftCoverage ||
      !Blocks.unique() ||
      Image.statedFunctionNameAt(F.Entry) != "__dev_alloc_name" ||
      Image.functionHasBytePatch(F.Entry))
    return false;
  auto Home = Stack.query(Args[2]);
  if (!Home || *Home > -4 || *Home % 4)
    return false;
  auto &Defs = Stack.definitions();
  const auto Def = [&](const MedVar &V, NdOp Code) -> const MedOp * {
    const auto D = Defs.find(V);
    return D.Op && !D.Ambiguous && D.Op->Opcode == Code ? D.Op : nullptr;
  };
  auto Is = [](const MedVar &V, unsigned Value) {
    return V.isConst() && V.ConstVal == Value;
  };
  auto Search = [&](const MedVar &V) -> const MedOp * {
    const auto *Op = Def(V, NdOp::CALL);
    if (!Op || Op->NumInputs != 3 || !Op->Inputs[0].isConst() ||
        !Is(Op->Inputs[2], '%') ||
        Image.statedFunctionNameAt(Op->Inputs[0].ConstVal) != "strchr" ||
        Image.functionHasBytePatch(Op->Inputs[0].ConstVal))
      return nullptr;
    return Op;
  };
  // On the accepted fallthroughs: match != NULL, match[1] == 'd'
  // and strchr(match + 2, '%') == NULL.
  auto Guard = [&](const MedBlock *From, const MedBlock &To, NdOp Code,
                   unsigned Value) -> const MedOp * {
    if (!From || From->Ops.empty() || From->Succs.size() != 2)
      return nullptr;
    const auto &Br = From->Ops.back();
    if (Br.Opcode != NdOp::COND_BR || !Br.Inputs[0].isConst() ||
        !llvm::is_contained(From->Succs, To.Id) ||
        Br.Inputs[0].ConstVal == To.StartAddr)
      return nullptr;
    const auto *Cmp = Def(Br.Inputs[1], Code);
    return Cmp && Is(Cmp->Inputs[1], Value) ? Cmp : nullptr;
  };
  auto SolePred = [&](const MedBlock *B) {
    return B && B->Preds.size() == 1 && B->ExceptionalPreds.empty()
               ? Blocks.first(B->Preds.front())
               : nullptr;
  };
  auto Accepted = [&](const MedBlock *Tail, const MedBlock &Next) {
    const auto *End = Guard(Tail, Next, NdOp::INT_NOTEQUAL, 0);
    const auto *Last = End ? Search(End->Inputs[0]) : nullptr;
    const auto *After = Last ? Def(Last->Inputs[1], NdOp::INT_ADD) : nullptr;
    if (!After || !Is(After->Inputs[1], 2))
      return false;
    const auto &Match = After->Inputs[0];
    const auto *First = Search(Match);
    if (!First || First->Inputs[1] != Args[1])
      return false;
    const auto *Byte = SolePred(Tail);
    const auto *Test = Guard(Byte, *Tail, NdOp::INT_NOTEQUAL, 'd');
    const auto *Load = Test ? Def(Test->Inputs[0], NdOp::LOAD) : nullptr;
    if (!Load || Load->Output.Size != 1 ||
        Load->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    const auto *Char = Def(Load->Inputs[0], NdOp::INT_ADD);
    const auto *Start = Guard(SolePred(Byte), *Byte, NdOp::INT_EQUAL, 0);
    return Char && Char->Inputs[0] == Match && Is(Char->Inputs[1], 1) &&
           Start && Start->Inputs[0] == Match;
  };
  bool Found = false;
  llvm::SmallVector<const MedBlock *, 8> Work{&Scan};
  llvm::SmallDenseSet<int, 8> Seen;
  while (!Work.empty()) {
    const auto *B = Work.pop_back_val();
    if (!B || B->Preds.empty() || B->isFunctionEntry(F.Entry) ||
        !B->ExceptionalPreds.empty())
      return false;
    if (!Seen.insert(B->Id).second)
      continue;
    for (int Id : B->Preds) {
      const auto *Pred = Blocks.first(Id);
      if (Accepted(Pred, *B))
        Found = true;
      else
        Work.push_back(Pred);
    }
  }
  return Found;
}

// kernel/trace/trace.c splits a dynamic format at a string conversion.
// trace_check_vprintf passes either str or (int precision, str). Check
// which side of the star test reaches this call, including the alternate
// edge that replaces the conversion by "%s". The saved parser index is
// live across the call, not another argument of trace_seq_printf.
std::optional<unsigned>
bindTraceString(const BinaryImage &Image, const MedFunc &F, MedBlock &B,
                const MedOp &Call, llvm::ArrayRef<MedVar> Args,
                const MedBlockIdIndex &Blocks, MedStackDeltaCache &Stack) {
  if (F.SkippedSSA || !F.CompleteLiftCoverage || !Blocks.unique() ||
      B.Preds.size() != 2 || !B.ExceptionalPreds.empty() || Args.size() < 4 ||
      !Image.LoadsAtLinkAddress || Image.IsRelocatable ||
      Image.statedFunctionNameAt(F.Entry) != "trace_check_vprintf" ||
      Image.functionHasBytePatch(F.Entry))
    return std::nullopt;
  auto &Defs = Stack.definitions();
  auto Def = [&](const MedVar &V, NdOp Code) -> const MedOp * {
    const auto D = Defs.find(V);
    return D.Op && !D.Op->Dead && D.Op->Opcode == Code ? D.Op : nullptr;
  };
  const auto *Seq = Def(Args[0], NdOp::INT_ADD);
  const auto *Fmt = Def(Args[1], NdOp::LOAD);
  if (!Seq || !Seq->Inputs[1].isConst() || !Fmt ||
      Defs.find(Args[1]).Block != &B)
    return std::nullopt;
  const auto *Field = Def(Fmt->Inputs[0], NdOp::INT_ADD);
  if (!Field || Field->Inputs[0] != Seq->Inputs[0] ||
      !Field->Inputs[1].isConst() || Field->Inputs[1] == Seq->Inputs[1])
    return std::nullopt;
  auto Buffer = [&](const MedVar &V) {
    const auto *Load = Def(V, NdOp::LOAD);
    const auto *At = Load ? Def(Load->Inputs[0], NdOp::INT_ADD) : nullptr;
    return At && V.Size == 8 && At->Inputs[0] == Field->Inputs[0] &&
           At->Inputs[1] == Field->Inputs[1] &&
           Load->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Load->MemoryOrdering == NdMemoryOrdering::None;
  };

  if (!Buffer(Args[1]))
    return std::nullopt;
  std::optional<bool> Star;
  std::optional<int> Fallback;
  for (int Id : B.Preds) {
    const auto *P = Blocks.first(Id);
    if (!P || P->Ops.empty() || !P->ExceptionalSuccs.empty())
      return std::nullopt;
    const auto &Br = P->Ops.back();
    if (Br.Opcode == NdOp::COND_BR) {
      const auto *Cmp = Def(Br.Inputs[1], NdOp::INT_NOTEQUAL);
      if (Star || !Br.Inputs[0].isConst() || P->Succs.size() != 2 || !Cmp ||
          Cmp->Inputs[0].Size != 1 || !Cmp->Inputs[1].isConst() ||
          Cmp->Inputs[1].ConstVal)
        return std::nullopt;
      Star = Br.Inputs[0].ConstVal == B.StartAddr;
    } else if (P->Succs.size() != 1)
      return std::nullopt;
    const MedOp *Term = nullptr;
    bool Defined = false;
    for (const auto &Op : llvm::reverse(P->Ops)) {
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::STORE && !Term) {
        if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            !Op.Inputs[1].isConst() || Op.Inputs[1].Size != 1 ||
            Op.Inputs[1].ConstVal)
          return std::nullopt;
        Term = Def(Op.Inputs[0], NdOp::INT_ADD);
        if (!Term || !Buffer(Term->Inputs[0]))
          return std::nullopt;
      } else if (Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::CALL ||
                 Op.Opcode == NdOp::INDIR_CALL) {
        if (!Term)
          return std::nullopt;
        if (Op.Opcode == NdOp::STORE && P->Succs.size() == 1 &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.MemoryOrdering == NdMemoryOrdering::None &&
            Op.Inputs[0] == Term->Inputs[0] && Op.Inputs[1].isConst() &&
            Op.Inputs[1].Size == 2 &&
            Op.Inputs[1].ConstVal == ('%' | ('s' << 8)) &&
            Term->Inputs[1].isConst() && Term->Inputs[1].ConstVal == 2)
          Fallback = Id;
        else if (Op.Opcode != NdOp::CALL || Op.NumInputs != 4 ||
                 !Op.Inputs[0].isConst() || !Buffer(Op.Inputs[1]) ||
                 Image.statedFunctionNameAt(Op.Inputs[0].ConstVal) !=
                     "strncpy" ||
                 Image.functionHasBytePatch(Op.Inputs[0].ConstVal))
          return std::nullopt;
        Defined = true;
        break;
      }
    }
    if (!Defined)
      return std::nullopt;
  }
  // The unsafe-string path resets star. It must join the plain call.
  if (!Star || *Star != !Fallback.has_value())
    return std::nullopt;
  const unsigned Count = *Star ? 4 : 3;
  const auto String = Defs.find(Args[Count - 1]);
  if (!String.Phi || String.Block != &B || Args[Count - 1].Size != 8)
    return std::nullopt;
  if (*Star) {
    const auto *Len = Def(Args[2], NdOp::INT_ZEXT);
    if (!Len || Len->Inputs[0].Size != 4 || Defs.find(Args[2]).Block != &B)
      return std::nullopt;
  }
  for (const auto &Op : B.Ops) {
    if (&Op == &Call)
      break;
    if (Op.Dead)
      continue;
    if (Op.Opcode == NdOp::STORE) {
      auto At = Stack.query(Op.Inputs[0]);
      if (!At || *At > -int(Op.Inputs[1].Size))
        return std::nullopt;
    }
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Output.Kind == MedVar::Reg &&
         (Op.Output.RegOff == x86reg::R8 || Op.Output.RegOff == x86reg::R9 ||
          (!*Star && Op.Output.RegOff == x86reg::RCX))))
      return std::nullopt;
  }
  // After the failed read the replacement string reaches the same
  // argument through a PHI. Only that incoming pointer is a relocation.
  if (Fallback) {
    auto &Phi = B.Phis[String.Phi - B.Phis.data()];
    auto It = llvm::find_if(
        Phi.Args, [&](const auto &A) { return A.first == *Fallback; });
    if (It == Phi.Args.end() || !It->second.isConst() ||
        !isX86LinuxLogData(Image, It->second.ConstVal, 1))
      return std::nullopt;
    It->second.Provenance = ConstantAddressProvenance::DataAddress;
  }
  return Count;
}

// i386 spills the replacement string instead of merging it in a PHI.
// The pushes already give the arity. Bind just the spill on the edge
// that writes "%s\0" through the very field reloaded for the call.
void bindStackedTraceString(const BinaryImage &Image, MedFunc &F,
                            const MedBlock &B, llvm::ArrayRef<MedVar> Args,
                            const MedBlockIdIndex &Blocks,
                            MedStackDeltaCache &Stack) {
  if (F.SkippedSSA || !F.CompleteLiftCoverage || !Blocks.unique() ||
      B.Preds.size() != 2 || !B.ExceptionalPreds.empty() ||
      !Image.LoadsAtLinkAddress || Image.IsRelocatable ||
      Image.statedFunctionNameAt(F.Entry) != "trace_check_vprintf" ||
      Image.functionHasBytePatch(F.Entry))
    return;
  auto &Defs = Stack.definitions();
  auto Def = [&](const MedVar &V, NdOp Code) -> const MedOp * {
    const auto D = Defs.find(V);
    return D.Op && !D.Op->Dead && D.Op->Opcode == Code ? D.Op : nullptr;
  };
  auto Address = [&](const MedOp &Op) {
    const auto *Ext = Def(Op.Inputs[0], NdOp::INT_ZEXT);
    return Ext ? Ext->Inputs[0] : Op.Inputs[0];
  };
  auto Plain = [](const MedOp &Op) {
    return Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Op.MemoryOrdering == NdMemoryOrdering::None;
  };
  auto Field = [&](const MedVar &V) -> const MedOp * {
    const auto *L = Def(V, NdOp::LOAD);
    return L && V.Size == 4 && Plain(*L) ? Def(Address(*L), NdOp::INT_ADD)
                                         : nullptr;
  };
  const auto *Fmt = Field(Args[1]);
  const auto *Str = Def(Args[2], NdOp::LOAD);
  if (!Fmt || !Fmt->Inputs[1].isConst() || !Str || !Plain(*Str) ||
      Args[2].Size != 4 || Defs.find(Args[1]).Block != &B ||
      Defs.find(Args[2]).Block != &B)
    return;
  const auto Slot = Stack.query(Str->Inputs[0]);
  if (!Slot || *Slot > -4)
    return;
  auto Setup = [](const MedOp &Op) {
    return Op.Dead || Op.Opcode == NdOp::INT_ADD ||
           Op.Opcode == NdOp::INT_ZEXT || Op.Opcode == NdOp::COPY;
  };
  for (const auto &Op : B.Ops) {
    if (&Op == Str)
      break;
    if (!Setup(Op))
      return;
  }
  for (int Id : B.Preds) {
    const auto *P = Blocks.first(Id);
    if (!P || P->Succs.size() != 1 || !P->ExceptionalSuccs.empty())
      continue;
    auto &Ops = F.Blocks[P - F.Blocks.data()].Ops;
    MedOp *Stores[3];
    unsigned N = 0;
    for (auto &Op : llvm::reverse(Ops)) {
      if (Setup(Op) || Op.Opcode == NdOp::BRANCH)
        continue;
      if (Op.Opcode != NdOp::STORE || !Plain(Op) || !Op.Inputs[1].isConst())
        break;
      Stores[N++] = &Op;
      if (N == 3)
        break;
    }
    if (N != 3)
      continue;
    const auto &Zero = Stores[0]->Inputs[1];
    const auto &Text = Stores[1]->Inputs[1];
    auto &V = Stores[2]->Inputs[1];
    const auto *End = Def(Address(*Stores[0]), NdOp::INT_ADD);
    const auto Buf = Address(*Stores[1]);
    const auto *Dst = Field(Buf);
    if (Zero.Size == 1 && !Zero.ConstVal && Text.Size == 2 &&
        Text.ConstVal == ('%' | ('s' << 8)) && End && End->Inputs[0] == Buf &&
        End->Inputs[1].isConst() && End->Inputs[1].ConstVal == 2 && Dst &&
        Dst->Inputs[0] == Fmt->Inputs[0] && Dst->Inputs[1] == Fmt->Inputs[1] &&
        V.Size == 4 && Stack.query(Stores[2]->Inputs[0]) == Slot &&
        isX86LinuxLogData(Image, V.ConstVal, 1))
      V.Provenance = ConstantAddressProvenance::DataAddress;
  }
}

// i386 may push a cmov of two literal formats directly, or spill it
// before a printing loop. Prove a private word through its entry store.
// Loop pushes must be disjoint too. Neither a matching numeric immediate nor
// the destination slot alone establishes address provenance.
MedOp *selectedFormat(const BinaryImage &Image, MedFunc &F, MedBlock &Block,
                      const MedOp &Call, const MedVar &Format,
                      const MedBlockIdIndex &Blocks,
                      MedStackDeltaCache &Stack) {
  if (F.SkippedSSA || !F.CompleteLiftCoverage || !Blocks.unique() ||
      !Image.LoadsAtLinkAddress || Image.IsRelocatable ||
      Image.functionHasBytePatch(F.Entry))
    return nullptr;
  auto &Defs = Stack.definitions();
  const auto Def = Defs.find(Format);
  if (!Def.Op || Def.Op->Dead || Def.Ambiguous || Def.Block != &Block ||
      Def.Op >= &Call || Format.Size != 4)
    return nullptr;
  if (Def.Op->Opcode == NdOp::SELECT)
    return &Block.Ops[Def.Op - Block.Ops.data()];
  if (Def.Op->Opcode != NdOp::LOAD ||
      Def.Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Def.Op->MemoryOrdering != NdMemoryOrdering::None)
    return nullptr;
  const auto Slot = Stack.query(Def.Op->Inputs[0]);
  if (!Slot || *Slot > -4 || *Slot < -limits::kMaxFrameSize)
    return nullptr;
  const auto &Entry = F.Blocks.front();
  const auto *B = &Block;
  llvm::SmallDenseSet<int, 4> Seen;
  while (B && Seen.insert(B->Id).second) {
    if (!B->ExceptionalPreds.empty())
      return nullptr;
    for (const auto &Op : llvm::reverse(B->Ops)) {
      if (Op.Dead || &Op == &Call || Op.Opcode == NdOp::LOAD)
        continue;
      if (Op.Opcode != NdOp::STORE) {
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::INTRINSIC ||
            opcodeSupportsMemoryAddressSpace(Op.Opcode))
          return nullptr;
        continue;
      }
      const auto At = Stack.query(Op.Inputs[0]);
      if (!At || Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None)
        return nullptr;
      const auto &Value = Op.Inputs[1];
      if (*At >= *Slot + 4 || *At <= *Slot - Value.Size)
        continue;
      if (B != &Entry || !Entry.Preds.empty() || *At != *Slot ||
          Value.Size != 4 || Value.isConst() || (B == &Block && &Op >= Def.Op))
        return nullptr;
      const auto Select = Defs.find(Value);
      if (!Select.Op || Select.Op->Dead || Select.Ambiguous ||
          Select.Block != &Entry || Select.Op->Opcode != NdOp::SELECT)
        return nullptr;
      return &F.Blocks.front().Ops[Select.Op - Entry.Ops.data()];
    }
    if (B == &Entry)
      return nullptr;
    const MedBlock *Prev = nullptr;
    for (int Id : B->Preds) {
      if (B == &Block && Id == B->Id)
        continue;
      if (Prev)
        return nullptr;
      Prev = Blocks.first(Id);
      if (!Prev)
        return nullptr;
    }
    B = Prev;
  }
  return nullptr;
}

// A loop can select a first and a subsequent format in a private
// stack word. The same call may be on the backedge. Require a full
// constant store on every path into the loop and the same arity for
// every replacement. Do not infer the string from an arbitrary load.
std::optional<unsigned> stackedLogArity(const BinaryImage &Image,
                                        const X86LinuxPatchSites::Logger &Log,
                                        const MedFunc &F, const MedBlock &Block,
                                        const MedOp &Call, const MedVar &Format,
                                        const MedBlockIdIndex &Blocks,
                                        MedStackDeltaCache &Stack,
                                        const RelocationSymbolIndex *Symbols) {
  if (F.SkippedSSA || !F.CompleteLiftCoverage || !Blocks.unique() ||
      Format.Size != 8 || Image.functionHasBytePatch(F.Entry))
    return std::nullopt;
  const auto Load = Stack.definitions().find(Format);
  if (!Load.Op || Load.Ambiguous || Load.Block != &Block ||
      Load.Op->Opcode != NdOp::LOAD ||
      Load.Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load.Op->MemoryOrdering != NdMemoryOrdering::None)
    return std::nullopt;
  const auto &Slot = Load.Op->Inputs[0];
  if (Slot.Kind != MedVar::Reg ||
      Slot.RegOff != getTargetRegInfo(Arch::X64).StackPointer)
    return std::nullopt;
  const auto Address = Stack.query(Slot);
  if (!Address || *Address > -8)
    return std::nullopt;
  llvm::SmallVector<const MedBlock *, 8> Work{&Block};
  llvm::SmallDenseSet<int, 8> Seen;
  std::optional<unsigned> Arity;
  while (!Work.empty()) {
    const auto *B = Work.pop_back_val();
    if (!B || !B->ExceptionalPreds.empty())
      return std::nullopt;
    if (!Seen.insert(B->Id).second)
      continue;
    bool Stored = false;
    for (const auto &Op : llvm::reverse(B->Ops)) {
      if (Op.Dead || &Op == &Call || Op.Opcode == NdOp::LOAD)
        continue;
      if (Op.Opcode == NdOp::STORE) {
        if (B == &Block || Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.Inputs[0] != Slot || Op.Inputs[1].Size != 8 ||
            !Op.Inputs[1].isConst())
          return std::nullopt;
        auto Words = formatIntegerArguments(Image, Op.Inputs[1].ConstVal, false,
                                            false, Symbols, &Log);
        if (!Words || (Arity && *Arity != Log.FixedCount + *Words))
          return std::nullopt;
        Arity = Log.FixedCount + *Words;
        Stored = true;
        break;
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC ||
          opcodeSupportsMemoryAddressSpace(Op.Opcode))
        return std::nullopt;
    }
    if (Stored)
      continue;
    if (B->Preds.empty() || B->StartAddr == F.Entry)
      return std::nullopt;
    for (int Pred : B->Preds)
      Work.push_back(Blocks.first(Pred));
  }
  return Arity;
}

// The linked quota_module_name table is a sequence of (id, name)
// followed by a null sentinel. Only its immutable, direct pointer field
// can supply a fixed request_module format domain. Do not replace the
// indexed load with one of the names, or assume a runtime string is plain.
bool plainModuleNames(const BinaryImage &Image, MedDefSiteIndex &Defs,
                      const MedVar &Format,
                      const RelocationSymbolIndex *Symbols,
                      const X86LinuxPatchSites::Logger &Logger) {
  const auto Load = Defs.find(Format);
  if (!Load.Op || Load.Ambiguous || Load.Op->Opcode != NdOp::LOAD ||
      Format.Size != 8 ||
      Load.Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load.Op->MemoryOrdering != NdMemoryOrdering::None)
    return false;
  const auto Address = Defs.find(Load.Op->Inputs[0]);
  if (!Address.Op || Address.Ambiguous || Address.Op->Opcode != NdOp::INT_ADD ||
      !Address.Op->Inputs[1].isConst() || Address.Op->Inputs[1].ConstVal < 8)
    return false;
  const auto Index = Defs.find(Address.Op->Inputs[0]);
  if (!Index.Op || Index.Ambiguous || Index.Op->Opcode != NdOp::INT_LEFT ||
      !Index.Op->Inputs[1].isConst() || Index.Op->Inputs[1].ConstVal != 4)
    return false;
  const auto *S = Image.findSymbolAt(Address.Op->Inputs[1].ConstVal - 8);
  if (!S || S->IsFunc || S->IsSection || S->IsBoundaryGuess ||
      S->Origin != NameOrigin::Stated || S->Name != "module_names" ||
      S->Size < 32 || S->Size % 16 ||
      !isX86LinuxLogData(Image, S->Addr, S->Size))
    return false;
  const auto *Table = Image.readVA(S->Addr, S->Size);
  if (!Table)
    return false;
  for (uint64_t I = 0; I < S->Size; I += 16) {
    const auto Id = llvm::support::endian::read32le(Table + I);
    const auto Name = llvm::support::endian::read64le(Table + I + 8);
    if (!Id || !Name)
      return !Id && !Name && I + 16 == S->Size;
    if (formatIntegerArguments(Image, Name, false, false, Symbols, &Logger) !=
        0)
      return false;
  }
  return false;
}

// kernel/bpf/disasm.c: cb_print(private_data, format, ...). GCC can
// coalesce the retpoline epilogue for many formats. Prove the two loads
// from the same incoming cbs and check every format on its own edge;
// treating the largest observed register as a formal reads dead lanes.
static std::optional<size_t>
bpfPrinterArity(const BinaryImage &Image, const MedFunc &F, MedBlock &Block,
                const MedOp &Call, llvm::MutableArrayRef<MedVar> Args,
                size_t StackWords, MedStackDeltaCache &Stack,
                const RelocationSymbolIndex *Symbols) {
  if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
      Call.SourceCallHint || Call.IntegerCallSignature || F.SourceTypeHint ||
      !F.CompleteLiftCoverage || Args.size() < 3 || Image.IsRelocatable ||
      !isLinuxKernelTypeImage(Image) || Image.functionHasBytePatch(F.Entry) ||
      Image.statedFunctionNameAt(F.Entry) != F.Name)
    return {};
  auto &Defs = Stack.definitions();
  const bool I386 = Image.Arch == Arch::X86;
  const unsigned Word = I386 ? 4 : 8;
  const auto Definition = [&](const MedVar &V, NdOp Code) -> const MedOp * {
    const auto Site = Defs.find(V);
    return !Site.Ambiguous && Site.Op && Site.Op->Opcode == Code &&
                   !Site.Op->Dead && Site.Op->Output.Size == Word
               ? Site.Op
               : nullptr;
  };
  const auto PrivateData = [&](MedVar V) {
    if (const auto *Copy = Definition(V, NdOp::COPY))
      V = Copy->Inputs[0];
    const auto *Load = Definition(V, NdOp::LOAD);
    if (!Load || Load->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    auto Address = Load->Inputs[0];
    if (I386) {
      const auto Ext = Defs.find(Address);
      if (!Ext.Op || Ext.Ambiguous || Ext.Op->Dead ||
          Ext.Op->Opcode != NdOp::INT_ZEXT || Address.Size != 8 ||
          Ext.Op->Inputs[0].Size != Word)
        return false;
      Address = Ext.Op->Inputs[0];
    }
    const auto *Field = Definition(Address, NdOp::INT_ADD);
    return Field && Field->Inputs[0].Kind == MedVar::Reg &&
           Field->Inputs[0].RegOff == (I386 ? x86reg::RAX : x86reg::RDI) &&
           Field->Inputs[0].Size == Word && !Field->Inputs[0].SSAVer &&
           Field->Inputs[1].isConst() && Field->Inputs[1].ConstVal == 3 * Word;
  };
  const auto Receiver = [&](const MedVar &V) {
    if (PrivateData(V))
      return true;
    if (!I386)
      return false;
    // The i386 dispatcher can reuse a stack word first as arithmetic
    // scratch, then to save private_data. Check the stores reaching
    // this particular reload rather than assigning a type to the slot.
    const auto *Reload = Definition(V, NdOp::LOAD);
    if (!Reload || Reload->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    const auto Resolve = [&](MedVar A) {
      if (A.Size == 8) {
        const auto D = Defs.find(A);
        if (!D.Ambiguous && D.Op && D.Op->Opcode == NdOp::INT_ZEXT &&
            D.Op->Inputs[0].Size == Word)
          A = D.Op->Inputs[0];
      }
      return Stack.query(A);
    };
    const auto Slot = Resolve(Reload->Inputs[0]);
    const auto *At = Defs.find(V).Block;
    if (!At || !Slot || *Slot >= 0)
      return false;
    const auto MayBeFrame = [&](const MedVar &A) {
      return safety::detail::aliasesWholeFrame(
          A, x86reg::RSP, x86reg::RBP,
          [&](const MedVar &U) { return Defs.find(U).Op; },
          [&](const MedVar &U) { return Defs.find(U).Phi; });
    };
    const auto Sources = safety::detail::reachingStackValues(
        F, At->Id, int(Reload - At->Ops.data()), *Slot, Word, Resolve,
        MayBeFrame,
        [&](const MedVar &A) { return !Resolve(A) && MayBeFrame(A); });
    return Sources.Complete && !Sources.Values.empty() &&
           llvm::all_of(Sources.Values, PrivateData);
  };
  const auto Payload = [&](const MedVar &V) -> std::optional<size_t> {
    if (!V.isConst() || V.Size != Word ||
        (V.Provenance != ConstantAddressProvenance::Unknown &&
         V.Provenance != ConstantAddressProvenance::DataAddress))
      return {};
    return formatIntegerArguments(Image, V.ConstVal, false, false, Symbols);
  };

  // At a non-merged site the register and stack words are already
  // recovered. Bind the format only on an exact match, even if the
  // callback register was spilled across another call. Do not trim.
  if (Args[1].isConst()) {
    if (!Receiver(Args[0]) || Payload(Args[1]) != Args.size() + StackWords - 2)
      return {};
    // Keep the retained i386 PUSH and its recovered argument in the
    // same image coordinates. Do not rewrite equal scalars elsewhere.
    if (I386) {
      auto Ops =
          llvm::MutableArrayRef(Block.Ops).take_front(&Call - Block.Ops.data());
      unsigned Pushes = 0;
      for (auto &Op : llvm::reverse(Ops)) {
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
          break;
        if (Op.Dead || Op.Opcode != NdOp::STORE || Op.Addr == Call.Addr)
          continue;
        if (Op.Inputs[0].Kind != MedVar::Reg ||
            Op.Inputs[0].RegOff != x86reg::RSP || Op.Inputs[1].Size != Word)
          break;
        if (++Pushes == 2) {
          if (Op.Inputs[1] == Args[1] &&
              Op.Inputs[1].Provenance == ConstantAddressProvenance::Unknown)
            Op.Inputs[1].Provenance = ConstantAddressProvenance::DataAddress;
          break;
        }
      }
    }
    Args[1].Provenance = ConstantAddressProvenance::DataAddress;
    return Args.size() + StackWords;
  }
  if (I386 || !Call.IsTailCall || StackWords)
    return {};
  const auto *Method = Definition(Call.Inputs[0], NdOp::LOAD);
  if (!Method || Method->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return {};
  const auto &Base = Method->Inputs[0];
  if (Base.Kind != MedVar::Reg || Base.RegOff != x86reg::RDI || Base.SSAVer ||
      Base.Size != 8)
    return {};
  const auto Data = Defs.find(Args[0]), Format = Defs.find(Args[1]);
  if (Data.Ambiguous || Format.Ambiguous || !Data.Phi || !Format.Phi ||
      Format.Block != &Block || Data.Block != &Block ||
      Data.Phi->ExceptionalEntry || Format.Phi->ExceptionalEntry ||
      Data.Phi->Args.size() != Format.Phi->Args.size())
    return {};
  std::optional<size_t> Count;
  for (const auto &[D, S] : llvm::zip(Data.Phi->Args, Format.Phi->Args)) {
    if (D.first != S.first || !Receiver(D.second))
      return {};
    const auto Words = Payload(S.second);
    if (!Words || (Count && *Count != 2 + *Words))
      return {};
    Count = 2 + *Words;
  }
  // Preserve the address on the incoming occurrence, not on the
  // merged integer. A linked kernel literal may lack its own symbol.
  if (Count && *Count <= Args.size()) {
    auto &Phi = Block.Phis[Format.Phi - Block.Phis.data()];
    for (auto &A : Phi.Args)
      A.second.Provenance = ConstantAddressProvenance::DataAddress;
  }
  return Count;
}

/// The constants \p V may hold, through the copies, constant offsets and
/// joins that define it: a few at most, or nullopt where a path gives
/// anything else.
std::optional<std::set<uint64_t>> constantsHeld(const MedVar &V,
                                                MedDefSiteIndex &Defs,
                                                int Depth = 0,
                                                bool KernelFormat = false) {
  constexpr size_t MaxConstants = 4;
  if (V.Size == 0 || V.Size > sizeof(uint64_t))
    return std::nullopt;
  const uint64_t Mask = V.Size == sizeof(uint64_t)
                            ? ~uint64_t(0)
                            : (uint64_t(1) << (8 * V.Size)) - 1;
  if (V.isConst())
    return std::set<uint64_t>{V.ConstVal & Mask};
  if (Depth > 8 || (V.Kind != MedVar::Reg && V.Kind != MedVar::Temp))
    return std::nullopt;
  const MedDefSite Site = Defs.find(V);
  if (Site.Ambiguous)
    return std::nullopt;
  if (Site.Phi) {
    // An exceptional entry supplies a value outside the normal predecessors.
    // Do not infer a format from just the normal incoming constants.
    if (Site.Phi->ExceptionalEntry)
      return std::nullopt;
    std::set<uint64_t> Joined;
    for (const auto &Arg : Site.Phi->Args) {
      const auto Each =
          constantsHeld(Arg.second, Defs, Depth + 1, KernelFormat);
      if (!Each)
        return std::nullopt;
      for (uint64_t Value : *Each)
        Joined.insert(Value & Mask);
      // A shared kernel log call may have one literal per incoming edge.
      // Admit that direct join only; each incoming expression still has
      // the normal bound, and a single unknown edge invalidates the set.
      if ((!KernelFormat || Depth != 0) && Joined.size() > MaxConstants)
        return std::nullopt;
    }
    return Joined;
  }
  const MedOp *Op = Site.Op;
  if (!Op || Op->NumInputs < 1)
    return std::nullopt;
  switch (Op->Opcode) {
  case NdOp::SELECT: {
    // A CSEL can choose between format pointers before a common logging
    // block. Both values must be known; the condition is not a candidate.
    if (!KernelFormat || Op->NumInputs != 3)
      return std::nullopt;
    std::set<uint64_t> Joined;
    for (unsigned I : {1u, 2u}) {
      const auto Each = constantsHeld(Op->Inputs[I], Defs, Depth + 1, true);
      if (!Each)
        return std::nullopt;
      for (uint64_t Value : *Each)
        Joined.insert(Value & Mask);
    }
    if (Joined.size() > MaxConstants)
      return std::nullopt;
    return Joined;
  }
  case NdOp::COPY:
  case NdOp::INT_ZEXT: {
    const auto Source =
        constantsHeld(Op->Inputs[0], Defs, Depth + 1, KernelFormat);
    if (!Source)
      return std::nullopt;
    std::set<uint64_t> Values;
    for (uint64_t Value : *Source)
      Values.insert(Value & Mask);
    return Values;
  }
  case NdOp::INT_ADD:
  case NdOp::INT_SUB: {
    if (Op->NumInputs != 2 || !Op->Inputs[1].isConst())
      return std::nullopt;
    const auto Base =
        constantsHeld(Op->Inputs[0], Defs, Depth + 1, KernelFormat);
    if (!Base)
      return std::nullopt;
    std::set<uint64_t> Moved;
    for (const uint64_t Value : *Base)
      Moved.insert((Op->Opcode == NdOp::INT_ADD
                        ? Value + Op->Inputs[1].ConstVal
                        : Value - Op->Inputs[1].ConstVal) &
                   Mask);
    return Moved;
  }
  default:
    return std::nullopt;
  }
}

/// arch_efi_call_virt passes the stringified member in X1. The physical
/// wrapper shifts all five X2..X6, irrespective of the service prototype.
std::optional<int> efiServiceWords(const BinaryImage &Image, va_t Name) {
  if (!linux_arm64::constantDataBytes(*Image.AArch64LinuxKernel, Name))
    return std::nullopt;
  const auto Text = formatText(Image, Name, false, false, nullptr);
  if (!Text)
    return std::nullopt;
  const std::string Service(Text->begin(), Text->end());
  return llvm::StringSwitch<std::optional<int>>(Service)
      .Cases({"set_time", "get_next_high_mono_count"}, 2 + 1)
      .Cases({"get_time", "set_wakeup_time"}, 2 + 2)
      .Case("ACPI_PRM_HANDLER.acpi_prm_handler", 2 + 2)
      .Cases({"get_wakeup_time", "get_next_variable", "update_capsule"}, 2 + 3)
      .Cases({"query_variable_info", "query_capsule_caps", "reset_system"},
             2 + 4)
      .Cases({"get_variable", "set_variable"}, 2 + 5)
      .Default(std::nullopt);
}

/// Clang can share one BL between several switch arms. Never use just
/// one predecessor or take a maximum over different service arities.
std::optional<int> efiRuntimeWords(const BinaryImage &Image, const MedVar &V,
                                   MedDefSiteIndex &Defs) {
  const auto Names = constantsHeld(V, Defs);
  if (!Names)
    return std::nullopt;
  std::optional<int> Words;
  for (va_t Name : *Names) {
    const auto Count = efiServiceWords(Image, Name);
    if (!Count || (Words && Count != Words))
      return std::nullopt;
    Words = Count;
  }
  return Words;
}

/// A constant format can be in a read-only literal pool as well as in
/// the call instruction. A mutable pointer cannot bound the argument list.
std::optional<size_t> armPrintWords(const BinaryImage &Image, const MedVar &V,
                                    MedDefSiteIndex &Defs) {
  auto Formats = constantsHeld(V, Defs);
  if (!Formats && V.Size == sizeof(uint32_t) &&
      Image.abiFormat() == BinaryFormat::COFF) {
    const auto Site = Defs.find(V);
    const MedOp *Op = Site.Op;
    if (Site.Ambiguous || !Op || Op->Opcode != NdOp::LOAD || !Op->NumInputs ||
        Op->MemoryOrdering != NdMemoryOrdering::None ||
        Op->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return std::nullopt;
    const auto Addresses = constantsHeld(Op->Inputs[0], Defs);
    if (!Addresses || Addresses->size() != 1)
      return std::nullopt;
    const auto Address = *Addresses->begin();
    const auto *Seg = Image.getSegmentFor(Address);
    const auto *Sec = Image.getSectionFor(Address);
    const auto *Data = Image.readVA(Address, sizeof(uint32_t));
    if (!Seg || !Seg->isReadable() || Seg->isWritable() ||
        (Sec && Sec->isWritable()) || !Data ||
        Image.hasBytePatchIn(Address, sizeof(uint32_t)))
      return std::nullopt;
    Formats.emplace().insert(llvm::support::endian::read32le(Data));
  }
  if (!Formats || Formats->empty())
    return std::nullopt;
  size_t Words = 0;
  for (const auto Format : *Formats) {
    const auto Count =
        formatIntegerArguments(Image, Format, /*SingleWord=*/true);
    if (!Count)
      return std::nullopt;
    Words = std::max(Words, *Count);
  }
  return Words;
}

std::optional<size_t>
win64WidePrintWords(const BinaryImage &Image, va_t Address,
                    const RelocationProvenanceIndex &Relocations) {
  const auto Units = win64WideFormat(Image, Address, &Relocations);
  if (!Units)
    return std::nullopt;
  const auto Types =
      objcFormatArgumentTypes(*Units, SourceCallTypeHint::FormatSyntax::Printf);
  if (!Types || !llvm::all_of(*Types, [](const TypeRef &T) {
        return T && (T->Kind == NdTypeKind::Ptr ||
                     (T->Kind == NdTypeKind::Int && T->Size && T->Size <= 8));
      }))
    return std::nullopt;
  return Types->size();
}

// A nearby zero-initialized local can look like extra arguments in the
// outgoing area. Only trim a surplus of zero words, never an explicit
// nonzero argument, a source declaration, or an unknown format.
void boundWin64WidePrintCalls(const BinaryImage &Image,
                              std::vector<MedFunc> &Funcs) {
  if (Image.abiFormat() != BinaryFormat::COFF)
    return;
  const size_t Registers =
      getTargetRegInfo(Image.Arch).integerParamRegs(Image.abiFormat()).size();
  std::optional<RelocationProvenanceIndex> Relocations;
  for (auto &F : Funcs)
    for (auto &Call : F.CallInfos) {
      if (Call.SourceCallHint || Call.ArgumentsFromPrototype ||
          Call.ArgumentsInCalleeRegisterOrder ||
          Call.FloatingRegisterArgCount > 0 || Call.VarArgFixedCount <= 0 ||
          Call.Args.size() <= Registers ||
          Call.Args.size() <= static_cast<size_t>(Call.VarArgFixedCount))
        continue;
      const Import *I = Image.findImportAt(Call.TargetAddr);
      if (!I ||
          !(coff_loader::isX64CRTStdioProvider(I->Module) ||
            coff_loader::isX86LegacyCRTProvider(I->Module) ||
            llvm::StringRef(I->Module).equals_insensitive("ntoskrnl.exe") ||
            llvm::StringRef(I->Module).equals_insensitive("ntdll.dll")))
        continue;
      const auto *Print = libc::libcVariadicForward(I->Name);
      if (!Print || Print->TheKind != libc::LibCVariadicForward::Kind::VaList ||
          !libc::variadicIn(*Print, libc::LibCVariant::Windows) ||
          !Print->Name.ends_with("printf") ||
          Print->FixedCount != Call.VarArgFixedCount ||
          Print->Fixed[Print->FixedCount - 1] != "const wchar_t *")
        continue;
      const auto &Format = Call.Args[Print->FixedCount - 1];
      if (!Format.isConst() || !isExactAddressProvenance(Format.Provenance))
        continue;
      if (!Relocations)
        Relocations.emplace(Image);
      const auto Count =
          win64WidePrintWords(Image, Format.ConstVal, *Relocations);
      if (!Count)
        continue;
      const size_t Used = Print->FixedCount + *Count;
      if (Used < Registers || Used >= Call.Args.size() ||
          !llvm::all_of(
              llvm::ArrayRef(Call.Args).drop_front(Used),
              [](const MedVar &V) { return V.isConst() && !V.ConstVal; }))
        continue;
      Call.Args.resize(Used);
      if (Call.ArgReadBytes.size() > Used)
        Call.ArgReadBytes.resize(Used);
      if (Call.StackArgumentOffsets.size() > Used - Registers)
        Call.StackArgumentOffsets.resize(Used - Registers);
    }
}

/// The words after its format that \p Call, a call to one of \p Wrappers with
/// a literal format, has the runtime read.
std::optional<size_t> win64PrintedWords(const BinaryImage &Image,
                                        const MedCallInfo &Call,
                                        MedDefSiteIndex &Defs,
                                        const std::set<va_t> &Wrappers) {
  if (!Wrappers.count(Call.TargetAddr) || Call.Args.empty() ||
      Call.ArgumentsFromPrototype || Call.SourceCallHint ||
      Call.ArgumentsInCalleeRegisterOrder || Call.IsIndirect ||
      Call.FloatingRegisterArgCount > 0)
    return std::nullopt;
  const auto Formats = constantsHeld(Call.Args[0], Defs);
  if (!Formats || Formats->size() != 1)
    return std::nullopt;
  return formatIntegerArguments(Image, *Formats->begin(), true);
}

/// An unoptimized Win64 caller can spill the entire register bank before
/// loading the words it uses. Require consecutive full-width saves in the
/// current frame and a reload from that bank. A computation using an incoming
/// register, by itself, says nothing about forwarding it to a callback.
bool reloadsWin64EntryWords(const AbiCallContext &C, int64_t CallSpDelta) {
  const auto &Layout = C.Layout;
  const int64_t Word = Layout.SlotBytes;
  if (CallSpDelta >= 0 || CallSpDelta < -limits::kMaxFrameSize || !Word ||
      Layout.Registers.empty() ||
      Layout.Registers.size() > limits::kMaxCallArgs ||
      &C.Blk != &C.Func.Blocks.front())
    return false;
  const int64_t Bytes = static_cast<int64_t>(Layout.Registers.size()) * Word;
  if (-CallSpDelta <= Layout.CallStackBase + Bytes)
    return false;

  std::optional<int64_t> Base;
  std::bitset<limits::kMaxCallArgs> Saved;
  const auto End =
      std::min<size_t>(C.CallIdx, limits::kMaxCallSetupStackProofWork);
  for (size_t I = 0; I < End; ++I) {
    const auto &Op = C.Blk.Ops[I];
    if (endsCallStackSetup(Op) || Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE)
      continue;
    if (!Op.NumInputs || Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    const auto Offset = C.CallStackOffset(Op.Inputs[0]);
    if (!Offset || *Offset <= Layout.CallStackBase ||
        *Offset > -CallSpDelta - Word || *Offset % Word)
      return false;
    if (Op.Opcode == NdOp::LOAD)
      return Op.NumInputs == 1 && Op.Output.Size == Word && Base &&
             Saved.count() == Layout.Registers.size() && *Offset >= *Base &&
             *Offset < *Base + Bytes;
    if (Op.NumInputs != 2)
      return false;
    const auto &V = Op.Inputs[1];
    if (V.Kind != MedVar::Reg || V.SSAVer || V.Size != Word)
      return false;
    const int Slot = Layout.registerIndex(V.RegOff);
    if (Slot < 0 || Saved[Slot])
      return false;
    const auto Start = *Offset - Slot * Word;
    if (Base && Start != *Base)
      return false;
    Base = Start;
    Saved.set(Slot);
  }
  return false;
}

// Win64 reserves four argument homes. A local printf can spill the
// three anonymous words even when the literal format consumes none.
// Only fill a missing value after following that exact va_list to UCRT.
bool win64LiteralPrint(const BinaryImage &Image, const MedCallInfo &Call,
                       MedDefSiteIndex &Defs, const std::set<va_t> &Wrappers) {
  return Call.Args.size() == 4 &&
         win64PrintedWords(Image, Call, Defs, Wrappers) == 0u;
}

/// A call passes a wrapper known to be variadic the arguments its caller sets.
/// Where its literal format reads \p Words further, the runtime prints what
/// their registers \p Regs hold.  \p Call and its operation \p Op mark each of
/// them that nothing sets (ReadUnknownArgument), which would otherwise take
/// the zero of an unread home.
void markMissingWin64PrintWords(MedCallInfo &Call, MedOp &Op, size_t Words,
                                llvm::ArrayRef<uint64_t> Regs,
                                llvm::function_ref<bool(size_t)> Unset) {
  const size_t Read = std::min(Words + 1, Regs.size());
  const auto Unknown =
      ReadUnknownArgument::make(sizeof(uint64_t), Call.Args[0].TheArch);
  for (size_t I = 1; I < std::min(Read, Call.Args.size()); ++I)
    if (Unset(I)) {
      Call.Args[I] = Unknown;
      Op.Inputs[I + 1] = Unknown;
    }
  const bool Counted =
      Op.CalleeRegisterArgs == static_cast<int>(Call.Args.size());
  while (Call.Args.size() < Read) {
    Call.Args.push_back(Unknown);
    Op.addInput(Unknown);
  }
  if (Counted)
    Op.CalleeRegisterArgs = static_cast<int8_t>(Call.Args.size());
}

// A selected caller may omit the forwarding body. When it is present,
// prove that the incoming register has no observer except the one slot
// in the first print. This includes exceptional phi arguments.
void bindWin64PrintWords(const BinaryImage &Image, std::vector<MedFunc> &Funcs,
                         llvm::ArrayRef<MedFunc> Bodies) {
  if (Image.Arch != Arch::X64 || Image.abiFormat() != BinaryFormat::COFF ||
      !llvm::any_of(Image.Imports, [](const Import &I) {
        return I.Name == "__stdio_common_vfprintf" &&
               coff_loader::isX64CRTStdioProvider(I.Module);
      }))
    return;
  const auto Regs =
      getTargetRegInfo(Arch::X64).integerParamRegs(Image.abiFormat());
  if (Regs.size() != 4)
    return;
  std::set<va_t> Wrappers;
  llvm::DenseSet<va_t> Seen;
  for (const auto &F : Bodies)
    for (const auto &C : F.CallInfos)
      if (!C.Args.empty() && C.Args.size() <= Regs.size() && !C.IsIndirect &&
          !C.SourceCallHint && !C.ArgumentsFromPrototype &&
          Seen.insert(C.TargetAddr).second &&
          med_calling_conv_detail::win64PrintForwarder(Image, C.TargetAddr))
        Wrappers.insert(C.TargetAddr);
  if (Wrappers.empty())
    return;
  std::map<va_t, unsigned> Optional;
  for (const auto &F : Bodies) {
    if (F.CallInfos.empty() ||
        !Wrappers.contains(F.CallInfos.front().TargetAddr) ||
        F.Params.size() != 4 || F.IsVariadic || F.SourceParametersBound ||
        F.SourceTypeHint || F.AnalysisOnly || F.SkippedSSA ||
        !F.CompleteLiftCoverage || !F.UnsafeIndirectBranchAddresses.empty() ||
        !F.IntegerArgumentRegisters.empty() || F.HasUnresolvedSEHFrame ||
        F.Blocks.empty() || Image.functionHasBytePatch(F.Entry))
      continue;
    const auto &First = F.CallInfos.front();
    const auto &B = F.Blocks.front();
    if (B.Id != First.BlockId || B.StartAddr != F.Entry || First.OpIdx < 0 ||
        static_cast<size_t>(First.OpIdx) >= B.Ops.size())
      continue;
    MedDefSiteIndex Defs(F);
    if (!win64LiteralPrint(Image, First, Defs, Wrappers))
      continue;
    const auto &Forward = B.Ops[First.OpIdx];
    if (Forward.Opcode != NdOp::CALL || Forward.NumInputs != 5 ||
        !Forward.Inputs[0].isConst() ||
        Forward.Inputs[0].ConstVal != First.TargetAddr ||
        Forward.Inputs[1] != First.Args[0])
      continue;
    for (size_t I = 1; I < 4; ++I) {
      const auto &P = F.Params[I];
      if (P.Kind != MedVar::Param || P.RegOff != Regs[I] || P.Id < 0 ||
          P.Size != sizeof(uint64_t))
        continue;
      const auto Used = [&](const MedVar &V) {
        return (V.Kind == MedVar::Reg || V.Kind == MedVar::Param) &&
               !V.SSAVer && (V.Id == P.Id || V.RegOff == P.RegOff);
      };
      if (!Used(First.Args[I]) || First.Args[I].Id != P.Id ||
          Forward.Inputs[I + 1] != First.Args[I])
        continue;
      bool Other = false;
      for (const auto &C : F.CallInfos)
        for (size_t J = 0; J < C.Args.size(); ++J)
          if ((&C != &First || I != J) && Used(C.Args[J]))
            Other = true;
      for (const auto &Block : F.Blocks) {
        for (const auto &Phi : Block.Phis) {
          Other |= Phi.ExceptionalEntry && Used(*Phi.ExceptionalEntry);
          for (const auto &[Pred, Arg] : Phi.Args)
            Other |= Used(Arg);
        }
        for (const auto &Op : Block.Ops) {
          // ABI setup may copy an entry argument onto itself.
          if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
              Op.Output == Op.Inputs[0])
            continue;
          for (unsigned J = 0; J < Op.NumInputs; ++J)
            if ((&Op != &Forward || J != I + 1) && Used(Op.Inputs[J]))
              Other = true;
        }
      }
      if (!Other)
        Optional[F.Entry] |= 1u << I;
    }
  }
  for (auto &F : Funcs) {
    if (F.CallInfos.empty() || F.SkippedSSA || !F.CompleteLiftCoverage ||
        F.AnalysisOnly || !F.UnsafeIndirectBranchAddresses.empty() ||
        Image.functionHasBytePatch(F.Entry))
      continue;
    std::optional<ValuesLeftByCalls> Left;
    std::optional<MedDefSiteIndex> Defs;
    llvm::DenseMap<int, MedBlock *> Blocks;
    // Selected LLVM bodies can still read the operands on the operation.
    // Require the two views to agree before changing either of them.
    const auto OperationOf = [&](const MedCallInfo &C) -> MedOp * {
      if (Blocks.empty())
        for (auto &B : F.Blocks)
          Blocks.try_emplace(B.Id, &B);
      auto *B = Blocks.lookup(C.BlockId);
      if (!B || C.OpIdx < 0 || static_cast<size_t>(C.OpIdx) >= B->Ops.size())
        return nullptr;
      auto &Op = B->Ops[C.OpIdx];
      return Op.Opcode == NdOp::CALL && Op.NumInputs == C.Args.size() + 1 &&
                     Op.Inputs[0].isConst() &&
                     Op.Inputs[0].ConstVal == C.TargetAddr &&
                     Op.Inputs[1] == C.Args[0]
                 ? &Op
                 : nullptr;
    };
    for (auto &C : F.CallInfos) {
      if (C.Args.empty() || C.Args.size() > Regs.size() || C.IsIndirect ||
          C.SourceCallHint || C.ArgumentsInCalleeRegisterOrder ||
          C.ArgumentsFromPrototype || C.FloatingRegisterArgCount > 0)
        continue;
      unsigned Mask = 0;
      size_t Words = 0;
      if (Wrappers.contains(C.TargetAddr)) {
        if (!Defs)
          Defs.emplace(F);
        const auto Printed = win64PrintedWords(Image, C, *Defs, Wrappers);
        Words = Printed.value_or(0);
        if (Printed == 0u && C.Args.size() == Regs.size())
          Mask = (1u << Regs.size()) - 1;
      } else if (auto It = Optional.find(C.TargetAddr);
                 It != Optional.end() && C.Args.size() == Regs.size())
        Mask = It->second;
      MedOp *Op = Mask || Words ? OperationOf(C) : nullptr;
      if (!Op)
        continue;
      const auto Unset = [&](size_t I) {
        const MedVar &Arg = C.Args[I];
        if (F.CallClobbers.empty() || Arg.Kind != MedVar::Reg ||
            Arg.Size != sizeof(uint64_t) || Op->Inputs[I + 1] != Arg)
          return false;
        if (!Left)
          Left.emplace(F);
        return Left->containsForRegister(Arg, Regs[I]);
      };
      if (Words)
        markMissingWin64PrintWords(C, *Op, Words, Regs, Unset);
      for (size_t I = 1; I < C.Args.size(); ++I) {
        auto &Arg = C.Args[I];
        if (!(Mask & (1u << I)) || !Unset(I))
          continue;
        Arg = MedVar::makeConst(0, sizeof(uint64_t),
                                ConstantAddressProvenance::Scalar);
        Op->Inputs[I + 1] = Arg;
      }
    }
  }
}

// A register can be promoted solely to fill an anonymous slot of
// printf's register save area in a forwarding call. A caller supplying
// a value still passes it, even for a writable format. At a call where
// the ABI supplies no word on any path, the forwarded slot is padding:
// va_arg may only inspect arguments actually supplied by that caller.
std::map<va_t, unsigned> armOptionalPrintWords(llvm::ArrayRef<MedFunc> Funcs,
                                               const BinaryImage &Image,
                                               const std::set<va_t> &Wrappers) {
  std::map<va_t, unsigned> Result;
  if (Wrappers.empty())
    return Result;
  const auto Regs =
      getTargetRegInfo(Arch::ARM).integerParamRegs(Image.abiFormat());
  for (const auto &F : Funcs) {
    if (F.Params.size() < 2 || F.Params.size() > Regs.size() || F.IsVariadic ||
        F.SourceParametersBound || F.SourceTypeHint || F.AnalysisOnly ||
        F.SkippedSSA || !F.CompleteLiftCoverage ||
        !F.UnsafeIndirectBranchAddresses.empty() || F.CallInfos.empty() ||
        !F.IntegerArgumentRegisters.empty() || F.HasUnresolvedSEHFrame)
      continue;
    const auto &First = F.CallInfos.front();
    if (!Wrappers.contains(First.TargetAddr) || First.IsIndirect ||
        First.SourceCallHint || First.ArgumentsFromPrototype ||
        First.Args.empty() || F.Blocks.empty() ||
        F.Blocks.front().Id != First.BlockId ||
        F.Blocks.front().StartAddr != F.Entry ||
        Image.functionHasBytePatch(F.Entry))
      continue;
    const auto &Ops = F.Blocks.front().Ops;
    if (First.OpIdx < 0 || static_cast<size_t>(First.OpIdx) >= Ops.size())
      continue;
    const auto &Op = Ops[First.OpIdx];
    if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst() ||
        Op.Inputs[0].ConstVal != First.TargetAddr)
      continue;
    MedDefSiteIndex Defs(F);
    const auto Required = armPrintWords(Image, First.Args[0], Defs);
    if (!Required) {
      // A directive whose ABI size we cannot classify may consume this
      // word as part of a pair. A plain literal has no such directive.
      const auto &Format = First.Args[0];
      if (!Format.isConst() ||
          !formatIntegerArguments(Image, Format.ConstVal, /*SingleWord=*/true,
                                  /*PlainInitialText=*/true))
        continue;
    }
    for (size_t I = 1 + Required.value_or(0);
         I < F.Params.size() && I < First.Args.size(); ++I) {
      const auto &P = F.Params[I];
      const auto Matches = [&](const MedVar &V) {
        return V.Kind == MedVar::Param && V.RegOff == Regs[I] && V.Id < 0;
      };
      if (!Matches(P) || !Matches(First.Args[I]))
        continue;
      bool Other = false;
      for (const auto &Call : F.CallInfos)
        for (size_t K = 0; K < Call.Args.size(); ++K)
          if ((&Call != &First || K != I) && Matches(Call.Args[K]))
            Other = true;
      for (const auto &Block : F.Blocks) {
        for (const auto &Phi : Block.Phis) {
          Other |= Phi.ExceptionalEntry && Matches(*Phi.ExceptionalEntry);
          for (const auto &[Pred, Arg] : Phi.Args)
            Other |= Matches(Arg);
        }
        for (const auto &Op : Block.Ops)
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            Other |= Matches(Op.Inputs[K]);
      }
      if (!Other)
        Result[F.Entry] |= 1u << I;
    }
  }
  return Result;
}

void bindForwardedPrintWords(std::vector<MedFunc> &Funcs,
                             const BinaryImage &Image,
                             const std::map<va_t, unsigned> &Optional) {
  if (Optional.empty())
    return;
  const auto Regs =
      getTargetRegInfo(Arch::ARM).integerParamRegs(Image.abiFormat());
  for (auto &F : Funcs) {
    if (F.CallInfos.empty())
      continue;
    std::optional<ValuesLeftByCalls> Left;
    for (auto &Call : F.CallInfos) {
      if (Call.SourceCallHint || Call.ArgumentsInCalleeRegisterOrder ||
          Call.IsIndirect || Call.FloatingRegisterArgCount > 0 ||
          Call.Args.empty() || Call.ArgumentsFromPrototype)
        continue;
      if (const auto It = Optional.find(Call.TargetAddr);
          It != Optional.end()) {
        if (!Left)
          Left.emplace(F);
        for (size_t I = 1; I < Call.Args.size() && I < Regs.size(); ++I)
          if ((It->second & (1u << I)) && Call.Args[I].Kind == MedVar::Reg &&
              Call.Args[I].Size == sizeof(uint32_t) &&
              Left->containsForRegister(Call.Args[I], Regs[I]))
            Call.Args[I] = MedVar::makeConst(0, sizeof(uint32_t),
                                             ConstantAddressProvenance::Scalar);
      }
    }
  }
}

/// MSVC's local wrapper still has a fixed register save area in C. Its
/// unused suffix is ABI padding, just like the overflow slots filled by
/// finalizeVariadicCallees. A declared variadic import has no such slots.
void boundARMPrintCalls(std::vector<MedFunc> &Funcs, const BinaryImage &Image) {
  const auto Wrappers = Image.abiFormat() == BinaryFormat::COFF
                            ? armPrintfForwarders(Funcs, Image)
                            : std::set<va_t>{};
  if (Wrappers.empty() && !Image.isELF())
    return;
  bindForwardedPrintWords(Funcs, Image,
                          armOptionalPrintWords(Funcs, Image, Wrappers));
  const auto Regs =
      getTargetRegInfo(Arch::ARM).integerParamRegs(Image.abiFormat());
  for (auto &F : Funcs) {
    if (F.CallInfos.empty())
      continue;
    MedDefSiteIndex Defs(F);
    for (auto &Call : F.CallInfos) {
      if (Call.SourceCallHint || Call.ArgumentsInCalleeRegisterOrder ||
          Call.IsIndirect || Call.FloatingRegisterArgCount > 0 ||
          Call.Args.empty())
        continue;
      const bool Local = Wrappers.contains(Call.TargetAddr);
      size_t Named = 1;
      if (!Local) {
        if (!Image.isELF() || Call.VarArgFixedCount <= 0)
          continue;
        const auto *Format =
            libc::libcPrintfFormat(importCalleeCName(Image, Call.TargetAddr));
        if (!Format || Format->ParamCount != Call.VarArgFixedCount)
          continue;
        Named = Format->ParamCount;
      }
      if (!Named || Named >= Call.Args.size())
        continue;
      const auto Words = armPrintWords(Image, Call.Args[Named - 1], Defs);
      if (!Words || Named + *Words >= Call.Args.size())
        continue;
      const size_t Used = Named + *Words;
      const size_t Count = Local ? std::max(Regs.size(), Used) : Used;
      if (Count > Call.Args.size())
        continue;
      Call.Args.resize(Count);
      for (size_t I = Used; I < Count; ++I)
        Call.Args[I] = MedVar::makeConst(0, sizeof(uint32_t),
                                         ConstantAddressProvenance::Scalar);
      if (Call.IntegerRegisterArgCount > static_cast<int>(Count))
        Call.IntegerRegisterArgCount = static_cast<int>(Count);
      if (Call.ArgReadBytes.size() > Count)
        Call.ArgReadBytes.resize(Count);
      const size_t Stack = Count > Regs.size() ? Count - Regs.size() : 0;
      if (Call.StackArgumentOffsets.size() > Stack)
        Call.StackArgumentOffsets.resize(Stack);
    }
  }
}

// A conditional scratch assignment can split the setup immediately before
// the type check. The two paths share a single header; only the short arm
// is optional. Do not pick one predecessor of a general PHI.
const MedBlock *commonLinuxCFISetup(const MedBlock &Check,
                                    const MedBlockIdIndex &Blocks) {
  if (Check.Preds.size() != 2 || Check.isRuntimeEntry())
    return nullptr;
  const auto *Header = Blocks.first(Check.Preds.front());
  const auto *Arm = Blocks.first(Check.Preds.back());
  if (!Header || !Arm || Header == Arm || Header == &Check || Arm == &Check)
    return nullptr;
  if (Arm->Succs.size() == 2)
    std::swap(Header, Arm);
  if (Header->Succs.size() != 2 || Header->Ops.empty() ||
      Header->Ops.back().Opcode != NdOp::COND_BR ||
      !llvm::is_contained(Header->Succs, Arm->Id) ||
      !llvm::is_contained(Header->Succs, Check.Id) || Arm->Preds.size() != 1 ||
      Arm->Preds.front() != Header->Id || Arm->Succs.size() != 1 ||
      Arm->Succs.front() != Check.Id || Header->isRuntimeEntry() ||
      !Header->ExceptionalSuccs.empty() || Arm->isRuntimeEntry() ||
      !Arm->ExceptionalSuccs.empty() || !Arm->Phis.empty())
    return nullptr;
  // X9..X17 are volatile scratch, not integer arguments, result storage
  // or the platform register. Do not cross loads, calls or partial merges.
  for (const auto &Op : Arm->Ops)
    if ((Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT) ||
        !Op.Inputs[0].isConst() || Op.Output.Kind != MedVar::Reg ||
        Op.Output.RegOff < a64reg::X9 || Op.Output.RegOff > a64reg::X17)
      return nullptr;
  return Header;
}

// Propagation may turn a physical MOV Xarg,Xsaved back into the entry
// value of Xarg. An entry declaration and a real self-move set up no
// argument. Require the original wide transfer from a saved register.
bool restoredLinuxArgument(const BinaryImage &Image, const MedOp &Op,
                           unsigned Slot, const MedBlock &Setup,
                           const MedBlock &Check, MedVar Target,
                           MedDefSiteIndex &Defs) {
  if (Op.OriginSeq < 0 || Op.Output.Size != 8 || Op.Inputs[0].Size != 8 ||
      Image.hasBytePatchIn(Op.Addr, 4))
    return false;
  const auto *Code = Image.readVA(Op.Addr, 4);
  if (!Code)
    return false;
  const uint32_t Word = readLE<uint32_t>(Code);
  const unsigned Source = (Word >> 16) & 31;
  if (Source < 19 || Source > 28 ||
      (Word & ~(31u << 16)) != (0xAA0003E0u | Slot))
    return false;

  // A saved pointer restored just to fetch ops->method is dispatch
  // scratch, not evidence of a callback parameter. Propagation can give
  // [Xsaved] and [Xarg] the same SSA base; only the latter uses this MOV.
  for (int I = 0; I < limits::kCallTargetSlotDepth && !Target.isConst(); ++I) {
    const auto Site = Defs.find(Target);
    if (Site.Ambiguous || !Site.Op ||
        (Site.Block != &Setup && Site.Block != &Check) ||
        (Site.Block == &Setup && Site.Op <= &Op))
      break;
    const auto &Def = *Site.Op;
    if (!Def.NumInputs)
      break;
    if (Def.Opcode == NdOp::LOAD) {
      const auto *Load = Image.readVA(Def.Addr, 4);
      if (!Load || Image.hasBytePatchIn(Def.Addr, 4))
        return false;
      // Rn is bits [9:5] for ordinary register-based A64 loads.
      const auto Insn = readLE<uint32_t>(Load);
      if ((Insn & 0x3B000000) != 0x18000000 && ((Insn >> 5) & 31) == Slot)
        return false;
    } else if (Def.Opcode != NdOp::COPY &&
               !(Def.Opcode == NdOp::INT_ADD && Def.NumInputs == 2 &&
                 Def.Inputs[1].isConst()))
      break;
    Target = Def.Inputs[0];
  }
  return true;
}

// Clang's AUT/poison check splits an authenticated tail's argument setup:
// its other successor traps, while the only continuing edge retains the
// preceding register definitions. Keep that setup across the check.
const MedBlock *authenticatedTailSetup(const MedBlock &Block, const MedOp &Call,
                                       const MedBlockIdIndex &Blocks) {
  if (!Blocks.unique() || Block.Preds.size() != 1 ||
      !Block.ExceptionalPreds.empty() || Call.Opcode != NdOp::INDIR_CALL ||
      Call.NumInputs != 1 || Block.Ops.size() != 3 || &Block.Ops[1] != &Call ||
      Block.Ops[2].Opcode != NdOp::RETURN)
    return nullptr;
  const auto &Auth = Block.Ops.front();
  const bool AuthenticatedTarget =
      Auth.Output == Call.Inputs[0] && aarch64PAuthMedShapeIsValid(Auth) &&
      Auth.Inputs[0].ConstVal ==
          static_cast<uint64_t>(Intrinsic::A64_AuthBranch);
  const MedBlock *Pred = Blocks.first(Block.Preds.front());
  if (!AuthenticatedTarget || !Pred || Pred->Succs.size() != 2 ||
      !Pred->ExceptionalSuccs.empty() || Pred->Ops.empty() ||
      Pred->Ops.back().Opcode != NdOp::COND_BR ||
      std::count(Pred->Succs.begin(), Pred->Succs.end(), Block.Id) != 1)
    return nullptr;
  if (!llvm::any_of(Pred->Ops, [](const MedOp &Op) {
        if (!aarch64PAuthMedShapeIsValid(Op))
          return false;
        const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
        const auto Auth = aarch64PAuthOperation(Id);
        const auto AuthLR = aarch64PAuthExtendedOperation(Id);
        return (Auth && Auth->Authenticate) || (AuthLR && AuthLR->Authenticate);
      }))
    return nullptr;
  const int Other = Pred->Succs[Pred->Succs.front() == Block.Id ? 1 : 0];
  const MedBlock *Fault = Blocks.first(Other);
  if (!Fault || !Fault->Succs.empty() || !Fault->ExceptionalSuccs.empty() ||
      Fault->Ops.size() != 1 || !hasValidMedIntrinsicId(Fault->Ops.front()))
    return nullptr;
  const auto &Trap = Fault->Ops.front();
  if (Trap.NumInputs != 2 || !Trap.Inputs[1].isConst() ||
      Trap.Inputs[0].ConstVal >= static_cast<uint64_t>(Intrinsic::_Count))
    return nullptr;
  return intrinsicNeverReturns(static_cast<Intrinsic>(Trap.Inputs[0].ConstVal),
                               Trap.Inputs[1].ConstVal)
             ? Pred
             : nullptr;
}

EntrySpKey entrySpKey(const MedVar &V) {
  return {static_cast<uint8_t>(V.Kind), V.Id, V.SSAVer,
          V.Kind == MedVar::Reg ? V.RegOff : 0, V.Size};
}

std::optional<int64_t> exactEntrySpDelta(const MedFunc &Func, Arch TheArch,
                                         const MedVar &Root) {
  const auto &TRI = getTargetRegInfo(TheArch);
  std::map<EntrySpKey, const MedOp *> Definitions;
  std::set<EntrySpKey> Ambiguous;
  std::map<EntrySpKey, const PhiNode *> Phis;
  std::set<EntrySpKey> AmbiguousPhis;
  for (const auto &Block : Func.Blocks) {
    for (const auto &Op : Block.Ops) {
      if (Op.Output.Kind != MedVar::Reg && Op.Output.Kind != MedVar::Temp)
        continue;
      const auto Key = entrySpKey(Op.Output);
      auto [It, Inserted] = Definitions.emplace(Key, &Op);
      if (!Inserted && It->second != &Op)
        Ambiguous.insert(Key);
    }
    for (const auto &Phi : Block.Phis) {
      const auto Key = entrySpKey(Phi.Output);
      auto [It, Inserted] = Phis.emplace(Key, &Phi);
      if (!Inserted && It->second != &Phi)
        AmbiguousPhis.insert(Key);
    }
  }

  std::set<EntrySpKey> Active;
  // Each load runs a reaching-stores walk over the whole function, which
  // evaluates every store address and call argument in it, loads among them:
  // without remembering what it found, the walks nest, exponentially through
  // a loop.  A value met again while it is evaluated depends on itself and
  // has no exact delta, wherever its evaluation began, so every result is
  // remembered.
  std::map<EntrySpKey, std::optional<int64_t>> Known;
  std::function<std::optional<int64_t>(const MedVar &)> Eval =
      [&](const MedVar &V) -> std::optional<int64_t> {
    if (V.isConst()) {
      if (V.Provenance != ConstantAddressProvenance::Unknown &&
          V.Provenance != ConstantAddressProvenance::Scalar)
        return std::nullopt;
      return static_cast<int64_t>(V.ConstVal);
    }
    if (V.Kind != MedVar::Reg && V.Kind != MedVar::Temp)
      return std::nullopt;
    if (V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer && V.SSAVer == 0)
      return int64_t{0};

    const auto Key = entrySpKey(V);
    if (Ambiguous.count(Key) || AmbiguousPhis.count(Key))
      return std::nullopt;
    if (const auto Found = Known.find(Key); Found != Known.end())
      return Found->second;
    if (!Active.insert(Key).second)
      return std::nullopt;
    auto It = Definitions.find(Key);
    if (It == Definitions.end()) {
      Active.erase(Key);
      Known.emplace(Key, std::nullopt);
      return std::nullopt;
    }
    const MedOp &Op = *It->second;
    std::optional<int64_t> Result;
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      if (Op.NumInputs >= 1)
        Result = Eval(Op.Inputs[0]);
      break;
    case NdOp::SUBBYTES:
      if (Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
          Op.Inputs[1].ConstVal == 0)
        Result = Eval(Op.Inputs[0]);
      break;
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      if (Op.NumInputs >= 2) {
        const MedVar &A = Op.Inputs[0];
        const MedVar &B = Op.Inputs[1];
        if (A.isConst() && !B.isConst()) {
          auto Base = Eval(B);
          if (Base)
            Result = Op.Opcode == NdOp::INT_ADD
                         ? std::optional<int64_t>(
                               *Base + static_cast<int64_t>(A.ConstVal))
                         : std::nullopt;
        } else if (!A.isConst() && B.isConst()) {
          auto Base = Eval(A);
          if (Base)
            Result = Op.Opcode == NdOp::INT_ADD
                         ? std::optional<int64_t>(
                               *Base + static_cast<int64_t>(B.ConstVal))
                         : std::optional<int64_t>(
                               *Base - static_cast<int64_t>(B.ConstVal));
        }
      }
      break;
    case NdOp::LOAD: {
      const MedVar *Address = safety::detail::memoryAddress(Op);
      if (!Address || Op.Output.Size == 0)
        break;
      auto TargetOffset = Eval(*Address);
      if (!TargetOffset)
        break;
      const MedBlock *LoadBlock = nullptr;
      int LoadIndex = -1;
      for (const auto &Block : Func.Blocks)
        for (size_t I = 0; I < Block.Ops.size(); ++I)
          if (&Block.Ops[I] == &Op) {
            LoadBlock = &Block;
            LoadIndex = static_cast<int>(I);
          }
      if (!LoadBlock)
        break;

      auto FindOp = [&](const MedVar &Value) -> const MedOp * {
        auto DefIt = Definitions.find(entrySpKey(Value));
        return DefIt == Definitions.end() || Ambiguous.count(entrySpKey(Value))
                   ? nullptr
                   : DefIt->second;
      };
      auto FindPhi = [&](const MedVar &Value) -> const PhiNode * {
        auto PhiIt = Phis.find(entrySpKey(Value));
        return PhiIt == Phis.end() || AmbiguousPhis.count(entrySpKey(Value))
                   ? nullptr
                   : PhiIt->second;
      };
      auto Resolve = [&](const MedVar &Value) { return Eval(Value); };
      auto MayBeFrame = [&](const MedVar &Value) {
        return safety::detail::aliasesWholeFrame(
            Value, TRI.StackPointer, TRI.FramePointer, FindOp, FindPhi);
      };
      auto AliasesWholeFrame = [&](const MedVar &Value) {
        return !Resolve(Value) && MayBeFrame(Value);
      };
      auto Reaching = safety::detail::reachingStackValues(
          Func, LoadBlock->Id, LoadIndex, *TargetOffset, Op.Output.Size,
          Resolve, MayBeFrame, AliasesWholeFrame);
      if (!Reaching.Complete || Reaching.Values.empty())
        break;
      for (const MedVar &Source : Reaching.Values) {
        auto Value = Eval(Source);
        if (!Value || (Result && *Result != *Value)) {
          Result.reset();
          break;
        }
        Result = Value;
      }
      break;
    }
    default:
      break;
    }
    Active.erase(Key);
    Known.emplace(Key, Result);
    return Result;
  };

  return Eval(Root);
}

struct ReachingStackPtrResult {
  std::optional<MedVar> Basis;
  std::optional<int64_t> Delta;
};

ReachingStackPtrResult
findReachingStackPtr(const MedFunc &Func, const TargetRegInfo &TRI, int BlockId,
                     int BeforeIdx, MedStackDeltaCache &StackDeltas,
                     const MedBlockIdIndex *Index = nullptr,
                     size_t *Remaining = nullptr, bool ComputeDelta = true) {
  // Walk transparent predecessors once and collect every boundary at which the
  // reaching SP becomes concrete: a local SP definition, an SP PHI, or a
  // function-entry block.  The former recursive walk only marked the current
  // DFS path active.  A large loop/diamond CFG therefore revisited the same
  // predecessor subgraph for every path and could grow exponentially while
  // recovering an otherwise ordinary call (for example an ARM memset in a
  // nested DP loop).  A state is fully described by its block and scan
  // boundary, so a visited worklist preserves the exact all-path agreement
  // check while making the traversal linear in the reachable CFG.
  using State = std::pair<int, int>;
  std::optional<MedBlockIdIndex> OwnBlocks;
  const MedBlockIdIndex &Blocks = Index ? *Index : OwnBlocks.emplace(Func);
  if (!Blocks.unique())
    return {};

  std::vector<State> Worklist{{BlockId, BeforeIdx}};
  // Every state but the first starts at its block's end: one flag per block
  // for those, and a set for any other.
  std::vector<char> EndVisited(Func.Blocks.size(), 0);
  std::set<State> OtherVisited;
  const auto Position = [&](const MedBlock *Block) -> std::optional<size_t> {
    const auto At = reinterpret_cast<uintptr_t>(Block);
    const auto Begin = reinterpret_cast<uintptr_t>(Func.Blocks.data());
    if (At < Begin || (At - Begin) % sizeof(MedBlock) ||
        (At - Begin) / sizeof(MedBlock) >= Func.Blocks.size())
      return std::nullopt;
    return (At - Begin) / sizeof(MedBlock);
  };
  std::optional<MedVar> CommonBasis;
  std::optional<int64_t> CommonDelta;
  bool BasisExact = true;
  bool DeltaExact = true;

  auto MergeBasis = [&](const MedVar &Value) {
    if (!BasisExact)
      return;
    if (CommonBasis && entrySpKey(*CommonBasis) != entrySpKey(Value)) {
      CommonBasis.reset();
      BasisExact = false;
      return;
    }
    CommonBasis = Value;
  };
  auto MergeDelta = [&](std::optional<int64_t> Delta) {
    if (!DeltaExact)
      return;
    if (!Delta || (CommonDelta && *CommonDelta != *Delta)) {
      CommonDelta.reset();
      DeltaExact = false;
      return;
    }
    CommonDelta = *Delta;
  };
  auto MergeBoundary = [&](const MedVar &Value) {
    MergeBasis(Value);
    if (ComputeDelta)
      MergeDelta(StackDeltas.query(Value));
  };

  while (!Worklist.empty()) {
    const State Current = Worklist.back();
    Worklist.pop_back();
    // A state whose block is missing ends the walk the first time it is
    // met, so looking the block up before marking the state changes nothing.
    const MedBlock *Found = Blocks.first(Current.first);
    if (!Found)
      return {};
    if (const auto At = Position(Found);
        At && Current.second == static_cast<int>(Found->Ops.size())) {
      if (std::exchange(EndVisited[*At], 1))
        continue;
    } else if (!OtherVisited.insert(Current).second) {
      continue;
    }
    const MedBlock &Block = *Found;
    if (Remaining) {
      for (size_t Work : {size_t{1}, Block.Ops.size(), Block.Phis.size(),
                          Block.Preds.size(), Block.ExceptionalPreds.size()}) {
        if (*Remaining < Work) {
          *Remaining = 0;
          return {};
        }
        *Remaining -= Work;
      }
    }
    const int Boundary =
        std::clamp(Current.second, 0, static_cast<int>(Block.Ops.size()));

    bool FoundBoundary = false;
    for (int I = Boundary - 1; I >= 0; --I) {
      const MedVar &Output = Block.Ops[I].Output;
      if (Output.Kind != MedVar::Reg || Output.Size == 0 ||
          Output.RegOff != TRI.StackPointer)
        continue;
      MergeBoundary(Output);
      FoundBoundary = true;
      break;
    }
    if (FoundBoundary)
      continue;

    for (const PhiNode &Phi : Block.Phis) {
      if (Phi.Output.Kind != MedVar::Reg || Phi.Output.Size == 0 ||
          Phi.Output.RegOff != TRI.StackPointer)
        continue;
      MergeBoundary(Phi.Output);
      FoundBoundary = true;
      break;
    }
    if (FoundBoundary)
      continue;

    // A landing pad has no ordinary predecessor: the unwinder enters it with
    // the stack pointer of the call it protects, which MedSSA carries over
    // the exceptional edge from the end of the block that call ends.
    if (Block.Preds.empty() && !Block.ExceptionalPreds.empty()) {
      for (const ExceptionalEdge &Edge : Block.ExceptionalPreds) {
        const MedBlock *Source = Blocks.first(Edge.BlockId);
        if (!Source)
          return {};
        Worklist.emplace_back(Edge.BlockId,
                              static_cast<int>(Source->Ops.size()));
      }
      continue;
    }

    // The runtime resumes the function on the frame it left, which its own
    // code reaches the resumed block with as well.
    if (Block.Role == MedBlockRole::HandlerResume)
      continue;

    if (Block.Preds.empty()) {
      CommonBasis.reset();
      BasisExact = false;
      MergeDelta(0);
      continue;
    }

    for (int PredId : Block.Preds) {
      const MedBlock *Pred = Blocks.first(PredId);
      if (!Pred)
        return {};
      Worklist.emplace_back(PredId, static_cast<int>(Pred->Ops.size()));
    }
  }

  ReachingStackPtrResult Result;
  if (BasisExact)
    Result.Basis = CommonBasis;
  if (DeltaExact)
    Result.Delta = CommonDelta;
  return Result;
}

// A scalar memory read can write the whole XMM register through a
// zero-extended temporary. Keep the register as the SSA operand. Only the
// loaded bytes carry the argument, even across a full-width copy. Require
// the register write here. A uniquely defined SSA temporary used by that
// write can come from an earlier block.
uint16_t localScalarWidth(const MedVar &V, const MedBlock &Block,
                          MedDefSiteIndex &Definitions, uint16_t SetupBytes) {
  const auto Producer = [&](const MedVar &Value) -> const MedOp * {
    const auto Site = Definitions.find(Value);
    if (Site.Ambiguous || !Site.Op ||
        (Value.Kind != MedVar::Temp && Site.Block != &Block) ||
        Site.Op->Output.Size != Value.Size)
      return nullptr;
    return Site.Op;
  };
  const auto *Write = Producer(V);
  if (Write && (SetupBytes == sizeof(float) || SetupBytes == sizeof(double)))
    return SetupBytes;
  if (Write && Write->Opcode == NdOp::COPY && Write->NumInputs == 1 &&
      Write->Inputs[0].Kind == MedVar::Temp && Write->Inputs[0].Size == V.Size)
    Write = Producer(Write->Inputs[0]);
  if (!Write || Write->Opcode != NdOp::INT_ZEXT || Write->NumInputs != 1)
    return 0;
  const auto &Lane = Write->Inputs[0];
  if (Lane.Kind != MedVar::Temp ||
      (Lane.Size != sizeof(float) && Lane.Size != sizeof(double)))
    return 0;
  const auto *Load = Producer(Lane);
  return Load && Load->Opcode == NdOp::LOAD && Load->NumInputs == 1 ? Lane.Size
                                                                    : 0;
}

// Project an unbound Win64 call only when every position survived assembly.
// An unprototyped C call promotes float to double. Keep the other carriers
// at their recovered widths and leave the native target unbound.
void projectPositionalScalars(MedCallInfo &Call, const MedOp &Op,
                              const TargetRegInfo &TRI,
                              llvm::ArrayRef<uint64_t> Vectors,
                              llvm::ArrayRef<int> RegisterSlots,
                              llvm::ArrayRef<int64_t> StackOffsets,
                              const MedBlock &Block,
                              MedDefSiteIndex &Definitions) {
  if (Call.SourceCalleeType || Call.SourceCallHint ||
      Call.VarArgFixedCount >= 0 || Call.ArgumentsFromPrototype ||
      Call.IndirectResultArgument || RegisterSlots.size() > Vectors.size() ||
      (!StackOffsets.empty() && RegisterSlots.size() != Vectors.size()) ||
      Call.Args.size() != RegisterSlots.size() + StackOffsets.size() ||
      (Op.Output.Size &&
       (Op.Output.Kind != MedVar::Reg || Op.Output.RegOff != TRI.IntReturnReg ||
        Op.Output.Size > TRI.PointerSize ||
        !llvm::isPowerOf2_32(Op.Output.Size))))
    return;
  for (size_t I = 0; I < RegisterSlots.size(); ++I)
    if (RegisterSlots[I] != int(I))
      return;
  for (size_t I = 0; I < StackOffsets.size(); ++I)
    if (StackOffsets[I] != int64_t(I * TRI.PointerSize))
      return;
  std::vector<TypeRef> Parameters;
  std::vector<uint16_t> Widths(Call.Args.size());
  for (size_t I = 0; I < Call.Args.size(); ++I) {
    const MedVar &V = Call.Args[I];
    if (V.Kind == MedVar::Unspecified || !llvm::isPowerOf2_32(V.Size))
      return;
    uint16_t Bound =
        Op.CalleeVectorSlots && I < RegisterSlots.size() && I + 1 < Op.NumInputs
            ? Op.vectorArgumentWidth(I + 1)
            : 0;
    if (Bound) {
      // A dispatcher binds the original register before SSA. Propagation
      // may replace the full register by the temporary it copied.
      if (V != Op.Inputs[I + 1] || V.Size != TRI.FPABIRegWidth ||
          (V.Kind != MedVar::Temp &&
           (V.Kind != MedVar::Reg || V.RegOff != Vectors[I])))
        return;
      // A forwarded result was bound as a whole register. Its defining
      // call can now establish the scalar returned there.
      if (Bound == TRI.FPABIRegWidth && V.Kind == MedVar::Reg &&
          V.RegOff == TRI.FPReturnReg) {
        const auto Site = Definitions.find(V);
        if (!Site.Ambiguous && Site.Op && Site.Op->Opcode == NdOp::CALL &&
            Site.Op->Output == V)
          Bound = Site.Op->CalleeFloatReturnBytes;
      }
      if (Bound != sizeof(float) && Bound != sizeof(double))
        return;
      Widths[I] = Bound;
      Parameters.push_back(NdType::makeFloat(Bound));
    } else if ((V.Kind == MedVar::Param || V.Kind == MedVar::Reg) &&
               TRI.isVectorReg(V.RegOff)) {
      if (I >= RegisterSlots.size() || V.RegOff != Vectors[I])
        return;
      if (V.Kind == MedVar::Param && V.Id == -1 && !StackOffsets.empty() &&
          (V.Size == sizeof(float) || V.Size == sizeof(double)))
        Widths[I] = V.Size;
      else if (V.Kind == MedVar::Reg && V.Size == TRI.FPABIRegWidth)
        Widths[I] =
            localScalarWidth(V, Block, Definitions, Op.indirectVectorBytes(I));
      if (!Widths[I])
        return;
      Parameters.push_back(NdType::makeFloat(Widths[I]));
    } else {
      if (V.Size > TRI.PointerSize)
        return;
      Parameters.push_back(NdType::makeInt(V.Size, false));
    }
  }
  if (llvm::none_of(Widths, [](uint16_t W) { return W != 0; }))
    return;
  Call.ArgReadBytes = std::move(Widths);
  Call.SourceCalleeType =
      NdType::makeFunc(Op.Output.Size ? NdType::makeInt(Op.Output.Size, false)
                                      : NdType::makeVoid(),
                       std::move(Parameters));
}
} // namespace

extern const AbiCallPolicy Win64AbiCallPolicy;
extern const AbiCallPolicy I386AbiCallPolicy;

std::map<const MedOp *, MedVar> sourceCallStackPointers(const MedFunc &Func,
                                                        Arch Architecture,
                                                        size_t &Remaining) {
  std::map<int, MedVar> Entries;
  return sourceCallStackPointers(Func, Architecture, Remaining, Entries);
}

std::map<const MedOp *, MedVar>
sourceCallStackPointers(const MedFunc &Func, Arch Architecture,
                        size_t &Remaining,
                        std::map<int, MedVar> &BlockEntries) {
  BlockEntries.clear();
  std::map<const MedOp *, MedVar> Result;
  const auto &TRI = getTargetRegInfo(Architecture);
  if (Func.SkippedSSA || Func.Blocks.empty())
    return Result;

  // Each block boundary has at most two changes: no reaching origin becomes
  // one exact definition, then conflicting origins make it unknown. Share
  // that fixed point across every call. Repeating the backward ABI query at
  // each call otherwise rescans the same large predecessor graph and exhausts
  // the source proof's budget on ordinary functions with many calls.
  struct Basis {
    enum Kind { NoOrigin, Exact, Unknown } State = NoOrigin;
    MedVar Value;

    bool merge(const Basis &Other) {
      if (Other.State == NoOrigin || State == Unknown)
        return false;
      if (State == NoOrigin) {
        *this = Other;
        return true;
      }
      if (Other.State == Unknown ||
          entrySpKey(Value) != entrySpKey(Other.Value)) {
        State = Unknown;
        return true;
      }
      return false;
    }
  };
  const auto Charge = [&](size_t Count) {
    if (Count > Remaining) {
      Remaining = 0;
      return false;
    }
    Remaining -= Count;
    return true;
  };
  const auto StackDefinition = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.Size &&
           Value.RegOff == TRI.StackPointer;
  };
  const size_t Count = Func.Blocks.size();
  std::map<int, size_t> Index;
  std::vector<Basis> Entries(Count), Exits(Count);
  std::vector<bool> EntryBoundary(Count), ExitBoundary(Count), Queued(Count);
  std::vector<std::vector<size_t>> Users(Count);
  std::vector<std::vector<const MedOp *>> InheritedCalls(Count);
  for (size_t I = 0; I < Count; ++I) {
    const auto &Block = Func.Blocks[I];
    for (size_t Work : {size_t{1}, Block.Ops.size()})
      if (!Charge(Work))
        return {};
    if (!Index.emplace(Block.Id, I).second)
      return {};
    for (const auto &Phi : Block.Phis) {
      if (!Charge(1))
        return {};
      if (StackDefinition(Phi.Output)) {
        Entries[I] = {Basis::Exact, Phi.Output};
        EntryBoundary[I] = true;
        break;
      }
    }
    std::optional<MedVar> LocalStack;
    if (EntryBoundary[I])
      LocalStack = Entries[I].Value;
    for (const auto &Op : Block.Ops) {
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          !Op.Dead) {
        if (!LocalStack)
          InheritedCalls[I].push_back(&Op);
        else if (LocalStack->Size == TRI.addressRegisterBytes())
          Result.emplace(&Op, *LocalStack);
      }
      // A local definition owns subsequent calls independently of incoming
      // paths. Retain only calls before that definition for the fixed point.
      if (StackDefinition(Op.Output)) {
        LocalStack = Op.Output;
        Exits[I] = {Basis::Exact, Op.Output};
        ExitBoundary[I] = true;
      }
    }
  }
  for (size_t I = 0; I < Count; ++I) {
    const auto &Block = Func.Blocks[I];
    if (!EntryBoundary[I]) {
      if (!Charge(Block.Preds.empty() ? Block.ExceptionalPreds.size()
                                      : Block.Preds.size()))
        return {};
      const auto Predecessor = [&](int Id) {
        const auto Found = Index.find(Id);
        if (Found == Index.end())
          Entries[I].State = Basis::Unknown;
        else
          Users[Found->second].push_back(I);
      };
      if (!Block.Preds.empty()) {
        for (int Pred : Block.Preds)
          Predecessor(Pred);
      } else if (!Block.ExceptionalPreds.empty()) {
        // Match the ABI walk: a landing pad without ordinary predecessors
        // inherits the source block's final SP unless an SP PHI owns it.
        for (const auto &Edge : Block.ExceptionalPreds)
          Predecessor(Edge.BlockId);
      } else if (Block.Role != MedBlockRole::HandlerResume) {
        Entries[I].State = Basis::Unknown;
      }
    }
    if (!ExitBoundary[I])
      Exits[I] = Entries[I];
  }
  std::deque<size_t> Pending;
  const auto Enqueue = [&](size_t I) {
    if (!Queued[I]) {
      Queued[I] = true;
      Pending.push_back(I);
    }
  };
  for (size_t I = 0; I < Count; ++I)
    if (Exits[I].State != Basis::NoOrigin)
      Enqueue(I);
  while (!Pending.empty()) {
    const size_t I = Pending.front();
    Pending.pop_front();
    Queued[I] = false;
    if (!Charge(1) || !Charge(Users[I].size()))
      return {};
    for (size_t User : Users[I])
      if (Entries[User].merge(Exits[I]) && !ExitBoundary[User]) {
        Exits[User] = Entries[User];
        Enqueue(User);
      }
  }
  // Publish inherited bases only after every incoming history has reached
  // the fixed point. Local bases were collected during the first scan, so
  // publishing does not revisit unrelated operations in large functions.
  for (size_t B = 0; B < Count; ++B) {
    if (!Charge(InheritedCalls[B].size()))
      return {};
    if (Entries[B].State == Basis::Exact &&
        Entries[B].Value.Size == TRI.addressRegisterBytes()) {
      BlockEntries.emplace(Func.Blocks[B].Id, Entries[B].Value);
      for (const MedOp *Call : InheritedCalls[B])
        Result.emplace(Call, Entries[B].Value);
    }
  }
  return Result;
}

bool hasBoundIntegerCallArguments(const MedOp &Op) {
  if (!Op.IntegerCallSignature || Op.ScalarCallSignature || Op.SourceCallHint ||
      Op.CalleeVariadicFrom >= 0 ||
      (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
      Op.NumInputs != Op.IntegerCallSignature->Parameters.size() + 1 ||
      Op.Inputs.size() < Op.NumInputs)
    return false;
  bool HasStack = false;
  for (size_t I = 0; I < Op.IntegerCallSignature->Parameters.size(); ++I) {
    const auto &Parameter = Op.IntegerCallSignature->Parameters[I];
    if ((Parameter.Bytes != 1 && Parameter.Bytes != 2 && Parameter.Bytes != 4 &&
         Parameter.Bytes != 8) ||
        Op.Inputs[I + 1].Size < Parameter.Bytes ||
        (Parameter.Kind != SourceABICarrierKind::IntegerRegister &&
         Parameter.Kind != SourceABICarrierKind::Stack) ||
        (HasStack && Parameter.Kind != SourceABICarrierKind::Stack))
      return false;
    HasStack |= Parameter.Kind == SourceABICarrierKind::Stack;
  }
  return true;
}

std::optional<FloatingCallArguments>
boundFloatingCallArguments(const MedOp &Op, Arch A, BinaryFormat F) {
  const auto &Registers = getTargetRegInfo(A);
  if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
      !Op.ScalarCallSignature ||
      (Op.SourceCallHint && (!Op.SourceCallHint->Signature.MIPSScalars ||
                             *Op.SourceCallHint->Signature.MIPSScalars !=
                                 *Op.ScalarCallSignature)) ||
      Op.CalleeVariadicFrom >= 0 ||
      Op.NumInputs != Op.ScalarCallSignature->Scalars.size() + 1)
    return std::nullopt;
  const auto &Signature = *Op.ScalarCallSignature;
  if (!Signature.ReturnBytes) {
    if (Signature.ReturnElements || Op.CalleeFloatReturnBytes ||
        Op.Output.Id >= 0 || Op.Output.Size)
      return std::nullopt;
  } else if (Signature.ReturnElements) {
    if ((A != Arch::AArch64 && !(isMIPS(A) && Signature.ReturnComplex)) ||
        Op.CalleeFloatReturnBytes || Op.Output.Kind != MedVar::Temp ||
        Op.Output.Size != Signature.ReturnBytes ||
        Signature.ReturnElements > Registers.FPReturnRegs.size())
      return std::nullopt;
  } else if (Signature.ReturnKind != NdTypeKind::Float) {
    if ((!isMIPS(A) && A != Arch::AArch64 && A != Arch::X64 && A != Arch::X86 &&
         A != Arch::ARM) ||
        Op.CalleeFloatReturnBytes ||
        (Signature.ReturnKind == NdTypeKind::Void
             ? Op.Output.Size != 0
             : Op.Output.Size != Signature.ReturnBytes ||
                   (integerResultInTemporary(A, Signature)
                        ? Op.Output.Kind != MedVar::Temp
                        : Op.Output.Kind != MedVar::Reg ||
                              Op.Output.RegOff != Registers.IntReturnReg)))
      return std::nullopt;
  } else if ((A != Arch::X86 && !isMIPS(A) && Signature.Scalars.empty()) ||
             Op.CalleeFloatReturnBytes != Signature.ReturnBytes ||
             Op.Output.Kind != MedVar::Reg ||
             (A == Arch::X86 ? (!Registers.isX87StackReg(Op.Output.RegOff) ||
                                Op.Output.Size != 10)
                             : Op.Output.RegOff != Registers.FPReturnReg) ||
             Op.Output.Size < Op.CalleeFloatReturnBytes) {
    return std::nullopt;
  }
  for (size_t I = 0; I < Signature.Scalars.size(); ++I)
    if (Op.Inputs[I + 1].Size < Signature.Scalars[I].Bytes)
      return std::nullopt;
  return floatingCallTypes(A, F, Signature) ? std::optional(Signature)
                                            : std::nullopt;
}

bool hasPositionalScalarProjection(const MedCallInfo &Call, Arch A,
                                   BinaryFormat F) {
  if (!Call.SourceCalleeType || A != Arch::X64 || F != BinaryFormat::COFF ||
      !Call.IsIndirect || Call.SourceCallHint || Call.ArgumentsFromPrototype ||
      Call.VarArgFixedCount >= 0 || Call.SourceCalleeType->FunctionVariadic ||
      Call.SourceCalleeType->ParamTypes.size() != Call.Args.size() ||
      Call.ArgReadBytes.size() != Call.Args.size())
    return false;
  const auto &TRI = getTargetRegInfo(A);
  const auto Vectors = TRI.floatingParamRegs(F);
  bool HasScalar = false;
  for (size_t I = 0; I < Call.Args.size(); ++I) {
    const auto &Type = Call.SourceCalleeType->ParamTypes[I];
    const auto &Arg = Call.Args[I];
    const uint16_t W = Call.ArgReadBytes[I];
    if (!Type || Type->Size != (W ? W : Arg.Size) ||
        Type->Kind != (W ? NdTypeKind::Float : NdTypeKind::Int))
      return false;
    if (W) {
      const bool Forwarded =
          Arg.Kind == MedVar::Param && Arg.Id == -1 && Arg.Size == W;
      const bool Loaded =
          (Arg.Kind == MedVar::Reg || Arg.Kind == MedVar::Temp) &&
          Arg.Size == TRI.FPABIRegWidth;
      if (I >= Vectors.size() || (!Forwarded && !Loaded) ||
          (Arg.Kind != MedVar::Temp && Arg.RegOff != Vectors[I]) ||
          (W != sizeof(float) && W != sizeof(double)))
        return false;
      HasScalar = true;
    }
  }
  return HasScalar;
}

bool recoveredVariadicVectorArgument(const MedCallInfo &Call, size_t Index,
                                     Arch A, BinaryFormat F) {
  const bool SeparateBanks =
      (A == Arch::AArch64 && F == BinaryFormat::ELF) ||
      (A == Arch::X64 && (F == BinaryFormat::ELF || F == BinaryFormat::MachO));
  if (!SeparateBanks || Call.VarArgFixedCount < 0 ||
      Index < static_cast<size_t>(Call.VarArgFixedCount) ||
      Call.IntegerRegisterArgCount < 0 || Call.FloatingRegisterArgCount <= 0 ||
      Index >= Call.Args.size() || Call.Args[Index].Size != 16 ||
      (Index < Call.ArgReadBytes.size() && Call.ArgReadBytes[Index] &&
       Call.ArgReadBytes[Index] != 16))
    return false;
  const size_t Integers = Call.IntegerRegisterArgCount;
  const size_t Floating = Call.FloatingRegisterArgCount;
  const auto &Registers = getTargetRegInfo(A);
  return Integers <= Registers.integerParamRegs(F).size() &&
         Floating <= Registers.floatingParamRegs(F).size() &&
         Integers <= Call.Args.size() &&
         Floating <= Call.Args.size() - Integers && Index >= Integers &&
         Index - Integers < Floating;
}

bool recoveredVariadicVectorArgument(const MedOp &Call, unsigned Input, Arch A,
                                     BinaryFormat F) {
  // This pre-SSA binding belongs to System V's independent register-bank
  // summaries. Other conventions recover their operands in MedCallInfo.
  const int Fixed = Call.CalleeVariadicFrom >= 0
                        ? Call.CalleeVariadicFrom
                        : Call.CalleeVariadicRegisterFrom;
  if (A != Arch::X64 || (F != BinaryFormat::ELF && F != BinaryFormat::MachO) ||
      Fixed < 0 || Call.CalleeRegisterArgs < 0 || Call.CalleeVectorArgs <= 0 ||
      !Input || Input >= Call.NumInputs ||
      Input <= static_cast<unsigned>(Fixed) ||
      Input <= static_cast<unsigned>(Call.CalleeRegisterArgs) ||
      Input > unsigned(Call.CalleeRegisterArgs + Call.CalleeVectorArgs) ||
      Call.Inputs[Input].Size != 16)
    return false;
  return Call.vectorArgumentWidth(Input) == 16;
}

std::optional<FloatingCallArguments>
recoveredFloatingCallArguments(const MedOp &Op, const MedCallInfo &Call, Arch A,
                               BinaryFormat F) {
  if (Op.ScalarCallSignature) {
    const auto Bound = boundFloatingCallArguments(Op, A, F);
    if (!Bound ||
        Call.VarArgFixedCount !=
            (Bound->FixedCount ? int(*Bound->FixedCount) : -1) ||
        Call.Args.size() != Bound->Scalars.size() ||
        Call.ArgReadBytes.size() != Call.Args.size())
      return std::nullopt;
    for (size_t I = 0; I < Call.Args.size(); ++I)
      if (!(Call.Args[I] == Op.Inputs[I + 1]) ||
          Call.ArgReadBytes[I] != Bound->Scalars[I].Bytes)
        return std::nullopt;
    return Bound;
  }
  const auto &Registers = getTargetRegInfo(A);
  if (A == Arch::AArch64 && Op.RegisterReturnFields && !Op.SourceCallHint &&
      !Call.IsIndirect && Call.VarArgFixedCount < 0 &&
      Call.IntegerRegisterArgCount >= 0 && Call.FloatingRegisterArgCount >= 0 &&
      static_cast<size_t>(Call.IntegerRegisterArgCount +
                          Call.FloatingRegisterArgCount) == Call.Args.size() &&
      Call.ArgReadBytes.size() == Call.Args.size()) {
    // The callee proof owns the result fields, and call-ABI recovery owns
    // the parameter banks and low scalar widths. Keep both when the caller
    // is exported without the callee: an unprototyped float becomes double.
    const auto &Fields = *Op.RegisterReturnFields;
    if (Fields.empty() || Fields.size() > Registers.FPReturnRegs.size())
      return std::nullopt;
    std::vector<TypeRef> Members;
    for (size_t I = 0; I < Fields.size(); ++I) {
      const auto &Field = Fields[I];
      if (!Field.IsFP || (Field.Size != 4 && Field.Size != 8) ||
          Field.Size != Fields.front().Size ||
          Field.RegOff != Registers.FPReturnRegs[I])
        return std::nullopt;
      Members.push_back(NdType::makeFloat(Field.Size));
    }
    auto Result = NdType::makeStruct(std::move(Members));
    Result->Passing = NdRecordPassing::ByValue;
    std::vector<TypeRef> Parameters;
    for (size_t I = 0; I < Call.Args.size(); ++I) {
      const bool Floating =
          I >= static_cast<size_t>(Call.IntegerRegisterArgCount);
      const uint16_t Bytes =
          Floating ? Call.ArgReadBytes[I] : Call.Args[I].Size;
      if (Call.Args[I].Size < Bytes)
        return std::nullopt;
      Parameters.push_back(Floating ? NdType::makeFloat(Bytes)
                                    : NdType::makeInt(Bytes, false));
    }
    return floatingCallArguments(A, F, Result, Parameters);
  }
  // ARM's recovered floating operands are whole D registers, which the
  // placement's back-filled S registers need not be: only a bound signature
  // types an ARM call.
  if (A == Arch::ARM || !Op.CalleeFloatReturnBytes || Op.SourceCallHint ||
      Call.VarArgFixedCount >= 0 || Call.IntegerRegisterArgCount != 0 ||
      Call.FloatingRegisterArgCount != static_cast<int>(Call.Args.size()) ||
      Call.ArgReadBytes.size() != Call.Args.size() ||
      Op.Output.Kind != MedVar::Reg ||
      Op.Output.RegOff != Registers.FPReturnReg ||
      Op.Output.Size < Op.CalleeFloatReturnBytes)
    return std::nullopt;
  std::vector<TypeRef> Parameters;
  for (size_t I = 0; I < Call.Args.size(); ++I) {
    if (Call.Args[I].Size < Call.ArgReadBytes[I])
      return std::nullopt;
    Parameters.push_back(NdType::makeFloat(Call.ArgReadBytes[I]));
  }
  return floatingCallArguments(
      A, F, NdType::makeFloat(Op.CalleeFloatReturnBytes), Parameters);
}

// Wide integer calls project their temporary into two return registers at
// the call PC. A missing projection is not evidence for the other word.
static size_t countSplitIntegerReturnWords(const MedBlock &Blk, size_t OI,
                                           const TargetRegInfo &TRI) {
  const MedOp &Op = Blk.Ops[OI];
  if (TRI.integerReturnWordBytes() != 4 || !TRI.IntReturnReg2 ||
      Op.Output.Kind != MedVar::Temp || Op.Output.Size != 2 * TRI.PointerSize)
    return 0;
  size_t Words = 0;
  auto isHalf = [&](const MedOp &Half, uint64_t RegOff, uint64_t Offset) {
    return Half.Opcode == NdOp::SUBBYTES && Half.Addr == Op.Addr &&
           Half.NumInputs == 2 && Half.Inputs[0] == Op.Output &&
           Half.Inputs[1].isConst() && Half.Inputs[1].ConstVal == Offset &&
           Half.Output.Kind == MedVar::Reg && Half.Output.RegOff == RegOff &&
           Half.Output.Size == TRI.PointerSize;
  };
  bool SawLow = false, SawHigh = false;
  while (OI + 1 + Words < Blk.Ops.size()) {
    const MedOp &Half = Blk.Ops[OI + 1 + Words];
    if (!SawLow &&
        isHalf(Half, TRI.IntReturnReg, TRI.integerReturnWordOffset(0)))
      SawLow = true;
    else if (!SawHigh &&
             isHalf(Half, TRI.IntReturnReg2, TRI.integerReturnWordOffset(1)))
      SawHigh = true;
    else
      break;
    ++Words;
  }
  return Words;
}

static bool promoteFloatCallResult(MedFunc &Func, MedBlock &Blk, size_t OI,
                                   uint16_t Size, Arch TheArch, int *FreshId) {
  const auto &TRI = getTargetRegInfo(TheArch);
  MedOp &Op = Blk.Ops[OI];
  if (Size == 0 || Op.CallSiteId == 0)
    return false;
  if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == TRI.FPReturnReg &&
      Op.Output.Size >= Size) {
    if (Op.CalleeFloatReturnBytes)
      return false;
    Op.CalleeFloatReturnBytes = Size;
    return true;
  }
  const bool HasIntegerResult =
      Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == TRI.IntReturnReg;
  // A call to a callee that never writes the integer return register has no
  // output (LowToMed).  Where that callee writes the floating-point one, the
  // result it is typed with is the call's only one.
  const bool HasNoResultYet =
      Op.Output.Kind == MedVar::Temp && Op.Output.Size == 0 &&
      callPreservesRegisterBytes(TheArch, Op.CallPreservedGPRs,
                                 TRI.IntReturnReg, TRI.FullRegWidth) &&
      !callPreservesRegisterBytes(TheArch, Op.CallPreservedGPRs,
                                  TRI.FPReturnReg, Size);
  const MedVar ExistingOutput = Op.Output;
  // Register DCE may already have removed an unused projection. Accept
  // either or both here only if the temporary has no other readers.
  size_t SyntheticWideHalves = countSplitIntegerReturnWords(Blk, OI, TRI);
  if (SyntheticWideHalves) {
    size_t Readers = 0;
    for (const MedBlock &Other : Func.Blocks) {
      for (const MedOp &User : Other.Ops)
        for (uint8_t I = 0; I < User.NumInputs; ++I)
          Readers += User.Inputs[I] == ExistingOutput;
      for (const PhiNode &Phi : Other.Phis)
        for (const auto &[Pred, Arg] : Phi.Args)
          Readers += Arg == ExistingOutput;
    }
    if (Readers != SyntheticWideHalves)
      SyntheticWideHalves = 0;
  }
  const bool HasSyntheticWideResult = SyntheticWideHalves != 0;
  if (!HasIntegerResult && !HasSyntheticWideResult && !HasNoResultYet)
    return false;
  auto ClobberIt = Func.CallClobbers.end();
  for (auto It = Func.CallClobbers.begin(); It != Func.CallClobbers.end();
       ++It) {
    if (It->CallSiteId != Op.CallSiteId || It->Value.Kind != MedVar::Reg ||
        It->Value.RegOff != TRI.FPReturnReg || It->Value.Size < Size)
      continue;
    if (ClobberIt == Func.CallClobbers.end() ||
        It->Value.Size < ClobberIt->Value.Size)
      ClobberIt = It;
  }
  if (ClobberIt == Func.CallClobbers.end()) {
    // A wrapper may never explicitly read the FP bank before its return.
    // SSA then has no tracked FP carrier to clobber. Introduce a fresh one
    // only when no existing FP-return read needs its SSA uses redirected.
    auto IsFPReturn = [&](const MedVar &V) {
      return V.Kind == MedVar::Reg && V.Size && V.RegOff == TRI.FPReturnReg;
    };
    for (const auto &Block : Func.Blocks) {
      for (const auto &Phi : Block.Phis)
        if (IsFPReturn(Phi.Output) ||
            llvm::any_of(Phi.Args, [&](const auto &Arg) {
              return IsFPReturn(Arg.second);
            }))
          return false;
      for (const auto &User : Block.Ops)
        if (llvm::any_of(llvm::ArrayRef(User.Inputs).take_front(User.NumInputs),
                         IsFPReturn) ||
            llvm::any_of(User.IntrinsicOutputs, IsFPReturn))
          return false;
    }
    for (const auto &Clobber : Func.CallClobbers)
      if (IsFPReturn(Clobber.Value))
        return false;
    MedVar Value;
    Value.Kind = MedVar::Reg;
    Value.Id =
        FreshId ? (*FreshId)++ : med_calling_conv_detail::nextValueId(Func);
    Value.SSAVer = 1;
    Value.RegOff = TRI.FPReturnReg;
    Value.Size = TRI.FPABIRegWidth ? TRI.FPABIRegWidth : Size;
    Value.TheArch = TheArch;
    Op.Output = Value;
  } else {
    Op.Output = ClobberIt->Value;
    Func.CallClobbers.erase(ClobberIt);
  }
  Op.CalleeFloatReturnBytes = Size;
  // The integer return registers are caller-saved scratch after a
  // floating-point call.  A remaining reader of the integer result, or of
  // either half, now observes that clobber instead of a fabricated result.
  if (HasIntegerResult)
    keepReplacedCallOutput(Func, Op, ExistingOutput);
  if (HasSyntheticWideResult) {
    const auto First = Blk.Ops.begin() + OI + 1;
    const auto Last = First + SyntheticWideHalves;
    for (auto Half = First; Half != Last; ++Half)
      keepReplacedCallOutput(Func, Op, Half->Output);
    Blk.Ops.erase(First, Last);
  }
  return true;
}

bool promoteFloatCallResult(MedFunc &Func, MedBlock &Blk, size_t OI,
                            uint16_t Size, Arch TheArch) {
  return promoteFloatCallResult(Func, Blk, OI, Size, TheArch, nullptr);
}

const AbiCallPolicy *abiCallPolicy(Arch A, BinaryFormat F) {
  static constexpr const AbiCallPolicy *Policies[] = {&Win64AbiCallPolicy,
                                                      &I386AbiCallPolicy};
  for (BinaryFormat Wanted : {F, BinaryFormat::Unknown})
    for (const AbiCallPolicy *P : Policies)
      if (P->TheArch == A && P->Format == Wanted)
        return P;
  return nullptr;
}

IntegerArgumentLayout integerArgumentLayoutOf(const MedFunc &Func,
                                              const TargetRegInfo &TRI) {
  if (Func.StackArgumentsOnly)
    return goStackArgumentLayout(TRI.TheArch);
  if (const std::optional<IntegerArgumentLayout> Go =
          goRegisterArgumentLayout(TRI.TheArch, Func.IntegerArgumentRegisters))
    return *Go;
  IntegerArgumentLayout Layout =
      TRI.integerArgumentLayout(Func.CC == CallingConv::Win64);
  if (!Func.IntegerArgumentRegisters.empty())
    Layout.Registers = Func.IntegerArgumentRegisters;
  return Layout;
}

std::optional<size_t>
boundedLibcArgumentCount(const BinaryImage *Image, llvm::StringRef Name,
                         std::optional<uint64_t> FirstArgument) {
  const auto LibC = Image ? libc::libcVariantOf(*Image)
                          : libc::libcVariantOf(BinaryFormat::Unknown);
  const auto *Forward = libc::libcVariadicForward(Name);
  if (!Forward ||
      Forward->TheKind != libc::LibCVariadicForward::Kind::Bounded ||
      !libc::variadicIn(*Forward, LibC) ||
      libc::isFloatingType(Forward->Type) ||
      llvm::any_of(
          llvm::ArrayRef(Forward->Fixed).take_front(Forward->FixedCount),
          libc::isFloatingType))
    return std::nullopt;
  // The libc wrapper moves machine words into the kernel argument bank.
  // Only the selected kernel handler establishes which of them are read.
  if (Image && runsUnderLinux(*Image) && FirstArgument &&
      libc::routineOfSymbol(Name, LibC) == "syscall")
    if (auto Count = linuxSyscallArgumentCount(Image->Arch, *FirstArgument))
      return Forward->FixedCount + *Count;
  return Forward->FixedCount + Forward->Count;
}

/// The tail transfer leaves the incoming stack untouched at entry or after
/// the single x86 CET marker that designates an indirect branch target.
static bool beginsWithTailTransfer(const BinaryImage *Img, va_t Entry,
                                   va_t Transfer) {
  if (Transfer == Entry)
    return true;
  if (!Img || (Img->Arch != Arch::X86 && Img->Arch != Arch::X64) ||
      Transfer < Entry || Transfer - Entry != x86::kEndbrLen)
    return false;
  const uint8_t *Prefix = Img->readVA(Entry, x86::kEndbrLen);
  return Prefix &&
         x86BranchTargetMarkerLength(Prefix, x86::kEndbrLen) == x86::kEndbrLen;
}

void recoverCallAbi(
    MedFunc &Func, Arch TheArch, const std::map<va_t, std::string> &FuncNames,
    const BinaryImage *Img, std::map<va_t, int> *CalleeRegArity,
    std::map<va_t, int> *CalleeTotalArity,
    const std::map<va_t, int> *CalleeFPArity,
    const std::map<va_t, uint16_t> *CalleeFPReturnSize,
    const std::map<va_t, std::vector<uint64_t>> *CalleeFPRegs,
    const std::map<va_t, bool> *CalleeHasSret,
    std::map<va_t, bool> *CalleeIsVariadic,
    const std::map<va_t, bool> *CalleeConsumesVaList,
    const std::set<va_t> *FrameLocalLeafCallees,
    const std::map<va_t, std::vector<uint64_t>> *CalleeIntRegs,
    const std::set<va_t> *VectorArgumentCallees,
    const std::map<va_t, PointerVariableCallee> *PointerCallees,
    const std::set<va_t> *PrototypeArgumentCallees,
    const RelocationSymbolIndex *RelocationSymbols,
    std::vector<va_t> *SummaryKeysRead,
    const std::map<va_t, std::map<uint64_t, uint16_t>> *CalleeFPScalarBytes,
    const std::map<va_t, int> *StackArgumentCallees,
    const FixedArityBounds *ArityBounds,
    const std::map<va_t, CalleeEntryRegisters> *EntryRegisterReads) {
  Func.CallInfos.clear();
  int LastStackInputVersion = 0;
  bool BoundFPResult = false;
  // Every callee summary, user prototype and name the recovery reads is at a
  // key it notes first.  It writes summaries only at the function's entry.
  auto noteRead = [SummaryKeysRead](va_t Key) {
    if (SummaryKeysRead)
      SummaryKeysRead->push_back(Key);
  };
  noteRead(Func.Entry);
  // Only the forwarding indirect call gets the wrapper's incoming
  // arguments. A direct call consuming its result has its own contract.
  const bool ForwardsIndirectly = Img && forwardsIndirectly(Func, *Img);

  const auto &TRI = getTargetRegInfo(TheArch);
  const AbiSpillContext SpillContext{
      Func, TRI,
      Img && Img->AArch64LinuxKernel ? nullptr : FrameLocalLeafCallees};
  const BinaryFormat Fmt = Img ? Img->abiFormat() : BinaryFormat::Unknown;
  const libc::LibCVariant LibC =
      Img ? libc::libcVariantOf(*Img) : libc::libcVariantOf(Fmt);
  const auto SEHReturns = TheArch == Arch::X86 && Fmt == BinaryFormat::COFF
                              ? getRegistrationSEHReturns(Func)
                              : std::nullopt;
  const auto SEHNonlocal = TheArch == Arch::X86 && Fmt == BinaryFormat::COFF
                               ? getRegistrationSEHNonlocalCalls(Func)
                               : std::nullopt;
  // Result normalization can erase unrelated operations during recovery.
  // Retain stable source identities, not pointers into an operation vector.
  std::map<std::tuple<int, va_t, int, va_t>, unsigned> SEHStackABIs;
  if (TheArch == Arch::X86 && Fmt == BinaryFormat::COFF)
    if (const auto Calls = getX86RegistrationSEHJumpCalls(Func))
      for (const auto &[Address, Call] : *Calls)
        SEHStackABIs.emplace(
            std::make_tuple(Call.Block, Address, Call.Operation->OriginSeq,
                            Call.Operation->Inputs[0].ConstVal),
            Call.stackArgumentWords());
  if (TheArch == Arch::X86 && Fmt == BinaryFormat::COFF)
    if (const auto Calls = getX86RegistrationSEHLocalUnwinds(Func))
      for (const auto &[Address, Call] : *Calls)
        SEHStackABIs.emplace(
            std::make_tuple(Call.Block, Address, Call.Operation->OriginSeq,
                            Call.Operation->Inputs[0].ConstVal),
            Call.Source->Runtime.Protocol ==
                    RegistrationLocalUnwindContract::Kind::EH4
                ? 3u
                : 2u);
  const auto FPParamRegs = TRI.floatingParamRegs(Fmt);
  const CallArgumentConvention *Convention =
      callArgumentConvention(TheArch, Fmt);
  const AbiCallPolicy *Policy = abiCallPolicy(TheArch, Fmt);
  const IntegerArgumentLayout DefaultIntegerLayout =
      TRI.integerArgumentLayout(Fmt);
  const bool KernelRegparm = TheArch == Arch::X86 && Fmt == BinaryFormat::ELF &&
                             Img && isLinuxKernelTypeImage(*Img);
  bool CheckedColdFrame = false;
  std::optional<int64_t> ColdFrame;
  // A routine with a platform prototype takes exactly its declared
  // parameters (detectRegisterParams): an incoming register past them is no
  // parameter it passes on, however its calls read the register.
  const std::optional<size_t> OwnPrototypeArgs =
      Convention && Convention->PrototypeArgCount
          ? Convention->PrototypeArgCount(Func.Name)
          : std::nullopt;
  auto takesIncomingRegister = [&](uint64_t RegOff) {
    if (!OwnPrototypeArgs)
      return true;
    const int Index = DefaultIntegerLayout.registerIndex(RegOff);
    return Index >= 0 && static_cast<size_t>(Index) < *OwnPrototypeArgs;
  };
  // The integer argument layout of the call being recovered: that of a
  // direct callee with its own register order (CalleeIntRegs), else the
  // convention's.  The parameters this function forwards are numbered in
  // the layout of the call that passes them on.
  IntegerArgumentLayout IntegerLayout = DefaultIntegerLayout;
  llvm::ArrayRef<uint64_t> IntParamRegs = IntegerLayout.Registers;
  auto regToIntArgIdx = [&](uint64_t RegOff) {
    return IntegerLayout.registerIndex(RegOff);
  };

  // isFPArgReg deliberately names only the ABI argument bank (v0-v7 /
  // xmm0-xmm7).  Outgoing overflow values may be computed in any vector
  // register before being stored to the call frame (clang commonly uses
  // AArch64 v16-v20).  Classify those stored values by the full vector bank,
  // while retaining the ARM high-half S-register exception encoded by
  // isFPArgReg.
  auto isFPValueReg = [&](uint64_t RegOff) {
    return TRI.isVectorReg(RegOff) || TRI.isFPArgReg(RegOff);
  };

  // Argument registers a forwarder passes straight through from its incoming
  // value (recovered only via the live-in fallback, never written in the
  // function), by register: promoted to real parameters after all calls are
  // processed.
  std::map<uint64_t, MedVar> PromoteParams;
  std::optional<MedVar> ForwardedResult;
  // The register order of the first call that passes one on, which a
  // forwarder without an order of its own takes its parameters in.
  std::vector<uint64_t> PromoteOrder;
  // Whether an operation of this function defines \p V; an entry self-copy
  // only names the incoming value.
  std::set<std::tuple<int, int, int>> DefinedValues;
  bool DefinedValuesBuilt = false;
  // What earlier calls left in each register, once a call asks.
  std::optional<ValuesLeftByCalls> LeftByCalls;
  auto callLeftovers = [&]() -> const ValuesLeftByCalls & {
    if (!LeftByCalls) {
      // Scalar return recovery visits calls in block-vector order. Exclude
      // all possible FP result fields before classifying joins, including
      // producers in blocks whose call outputs have not been rebound yet.
      std::map<uint32_t, uint16_t> FloatingResults;
      if (CalleeFPReturnSize)
        for (const auto &Block : Func.Blocks)
          for (const auto &Call : Block.Ops)
            if (Call.Opcode == NdOp::CALL && Call.CallSiteId &&
                Call.NumInputs && Call.Inputs[0].isConst())
              if (const auto Found =
                      CalleeFPReturnSize->find(Call.Inputs[0].ConstVal);
                  Found != CalleeFPReturnSize->end() && Found->second)
                FloatingResults.emplace(Call.CallSiteId, Found->second);
      std::vector<MedVar> PossibleResults;
      for (const auto &Clobber : Func.CallClobbers)
        if (const auto Found = FloatingResults.find(Clobber.CallSiteId);
            Found != FloatingResults.end() &&
            Clobber.Value.Kind == MedVar::Reg &&
            Clobber.Value.RegOff == TRI.FPReturnReg &&
            Clobber.Value.Size >= Found->second)
          PossibleResults.push_back(Clobber.Value);
      LeftByCalls.emplace(Func, PossibleResults);
    }
    return *LeftByCalls;
  };
  auto isDefinedValue = [&](const MedVar &V) {
    if (!DefinedValuesBuilt) {
      for (const auto &B : Func.Blocks) {
        for (const auto &Phi : B.Phis)
          DefinedValues.insert({static_cast<int>(Phi.Output.Kind),
                                Phi.Output.Id, Phi.Output.SSAVer});
        for (const auto &O : B.Ops)
          if (!(O.Opcode == NdOp::COPY && O.NumInputs >= 1 &&
                O.Inputs[0] == O.Output))
            DefinedValues.insert({static_cast<int>(O.Output.Kind), O.Output.Id,
                                  O.Output.SSAVer});
      }
      DefinedValuesBuilt = true;
    }
    return DefinedValues.count({static_cast<int>(V.Kind), V.Id, V.SSAVer}) != 0;
  };

  // The floating-point analogue of PromoteParams: FP/vector argument registers
  // (v0-7 / d0-7 / xmm0-7) a pure tail-call forwarder passes straight through
  // into its call.  `double cmag(c){return cabs(c);}` lowers at -O2 to a lone
  // `b _cabs`, so the incoming d0/d1 never appear as a write the FP-argument
  // scan can find; without surfacing them the emitter forwards an uninitialised
  // register (the call gets `0.0`).
  std::map<int, MedVar> PromoteFPParams;

  // Set to the scalar FP return width (4 float / 8 double) when this function
  // is a pure tail-call forwarder to a scalar-FP-returning libc callee: it
  // returns that callee's FP value, but inferReturnType ran before call
  // recovery and saw only the integer return register the rewritten CALL
  // nominally writes, so the return type must be corrected to floating point
  // here.  The block id and CALL address pin the forwarding CALL so its result
  // register (and the RETURN that reads it) can be rewired to the FP return
  // register after argument recovery.
  uint16_t ForwarderFPRetSize = 0;
  int ForwarderFPRetBlk = -1;
  va_t ForwarderFPRetCallAddr = 0;

  // Prove an untouched incoming FP argument at this call, including a framed
  // wrapper. A prior call, register write, join, or exceptional entry ends
  // the proof. Nothing after this call can change its incoming argument.
  std::map<int, const MedBlock *> FPPredecessors;
  auto incomingFPArgument = [&](const MedBlock &Block, size_t Before,
                                uint64_t Reg) {
    const MedBlock *Current = &Block;
    std::set<int> Seen;
    auto Writes = [&](const MedVar &V) {
      return V.Kind == MedVar::Reg && V.Size && V.RegOff <= Reg &&
             Reg - V.RegOff < V.Size;
    };
    while (Current && Seen.insert(Current->Id).second) {
      for (size_t I = Before; I-- > 0;) {
        const auto &Previous = Current->Ops[I];
        if (isAbiRecoveryBarrier(Previous, /*RegistersOnly=*/true) ||
            Writes(Previous.Output) ||
            llvm::any_of(Previous.IntrinsicOutputs, Writes))
          return false;
      }
      if (!Current->Phis.empty() || !Current->ExceptionalPreds.empty())
        return false;
      if (Current == &Func.Blocks.front())
        return Current->Preds.empty();
      if (Current->Preds.size() != 1)
        return false;
      const int Pred = Current->Preds.front();
      // Build once, only when a proof leaves its call block. A long linear
      // wrapper must not search the whole block vector for every predecessor.
      if (FPPredecessors.empty())
        for (const auto &Candidate : Func.Blocks)
          FPPredecessors.emplace(Candidate.Id, &Candidate);
      const auto Found = FPPredecessors.find(Pred);
      if (Found == FPPredecessors.end())
        return false;
      Current = Found->second;
      Before = Current->Ops.size();
    }
    return false;
  };

  // Stack-argument slots a tail-call forwarder passes straight through from its
  // own incoming stack frame (the `jmp callee` reuses it, so there is no
  // store): promoted to incoming stack parameters after all calls are
  // processed.
  std::set<int> PromoteStackParams;

  // Deferred operations split outgoing stores into stack slots or join
  // register words into scalar arguments. Inserted into the block and the call
  // indices fixed up after every call is processed, so the in-progress scan
  // indices stay valid.  Their fresh output ids start past every existing id.
  struct LaneInsert {
    int BlockId;
    int BeforeOpIdx;
    std::vector<MedOp> Ops;
  };
  std::vector<LaneInsert> Pending;
  int FreshId = med_calling_conv_detail::nextValueId(Func);

  // Operation insertion is deferred until after this loop. Result
  // normalization can erase operations, so it invalidates every definition
  // and value cache below. PHI insertion resets the stack-query owner too.
  // Indexing avoids rescanning the function for each stack-chain link.
  MedDefinitionIndex Definitions(Func);
  MedStackDeltaCache StackDeltas(Func, TRI, Fmt);
  MedDefSiteIndex &DefSites = StackDeltas.definitions();
  // The loop adds no blocks, so one index serves every call's walks.
  const MedBlockIdIndex BlockIds(Func);
  std::optional<safety::detail::ExactPhiGraph> ArgumentGraph;
  std::optional<OwnFramePlaces> OwnPlaces; // once a call asks
  const auto ownPlaces = [&]() -> const OwnFramePlaces & {
    if (!OwnPlaces)
      OwnPlaces.emplace(Func, TRI, [&](const MedVar &Address) {
        return StackDeltas.query(Address);
      });
    return *OwnPlaces;
  };
  // The stack bytes a routine of this image takes, by its own recovery.
  const auto stackBytesOf = [&](const MedOp &Call) -> std::optional<int64_t> {
    if (Call.Opcode != NdOp::CALL || !Call.NumInputs ||
        !Call.Inputs[0].isConst() || !CalleeRegArity || !CalleeTotalArity)
      return std::nullopt;
    const va_t Entry = Call.Inputs[0].ConstVal;
    noteRead(Entry);
    const auto Registers = CalleeRegArity->find(Entry);
    const auto All = CalleeTotalArity->find(Entry);
    if (Registers == CalleeRegArity->end() || Registers->second < 0 ||
        All == CalleeTotalArity->end() || All->second < Registers->second)
      return std::nullopt;
    if (CalleeIsVariadic)
      if (const auto It = CalleeIsVariadic->find(Entry);
          It != CalleeIsVariadic->end() && It->second)
        return std::nullopt;
    return int64_t(All->second - Registers->second) * TRI.PointerSize;
  };
  std::optional<PushedCallWords> PushedWords;
  if (Convention && Convention->ArgumentsPushed &&
      !(Img && isGoCode(*Img, Func.Entry)))
    PushedWords.emplace(
        Func, TRI, BlockIds, StackDeltas, ownPlaces, stackBytesOf,
        TheArch == Arch::X86 && Fmt == BinaryFormat::COFF ? Img : nullptr);
  const auto WriterSlot = TheArch == Arch::X64 && Fmt == BinaryFormat::ELF &&
                                  Img && Func.Name == "apply_relocate_add"
                              ? relocationWriterSlot(*Img, Func, StackDeltas)
                              : std::nullopt;
  const bool ColdX64 = TheArch == Arch::X64 && Fmt == BinaryFormat::ELF &&
                       Img && x86LinuxColdPart(*Img, Func.Entry);
  const bool ColdPart = KernelRegparm && x86LinuxColdPart(*Img, Func.Entry);
  const MedBlock *EntryBlock = nullptr;
  const MedBlock *ColdPreheader = nullptr;
  for (const MedBlock &Block : Func.Blocks) {
    const bool Synthetic =
        ColdPart && Block.Role == MedBlockRole::EntryPreheader;
    if ((!Synthetic && Block.StartAddr != Func.Entry) || !Block.Preds.empty() ||
        !Block.ExceptionalPreds.empty())
      continue;
    if (Synthetic)
      ColdPreheader = &Block;
    else
      EntryBlock = &Block;
  }
  // A synthetic edge proves only an individual PHI arm. It is not a
  // machine entry and must not change the inherited register order.
  const bool MayBindWord = KernelRegparm && (EntryBlock || ColdPreheader) &&
                           !Func.ExactRegisterParameters &&
                           !Func.SourceParametersBound &&
                           !Func.StackArgumentsOnly && !Func.SkippedSSA;
  const bool MayForwardRegparm = MayBindWord && EntryBlock;
  const auto RegparmInput = [&](const MedVar &V) {
    if (V.Kind != MedVar::Reg || V.SSAVer != 0 ||
        !llvm::is_contained(Convention->AlternateRegisterOrder, V.RegOff))
      return false;
    const auto Site = DefSites.find(V);
    return Site.Op && !Site.Ambiguous && Site.Block == EntryBlock &&
           med_calling_conv_detail::isEntryLiveInCopy(*Site.Op, V.RegOff);
  };
  const auto ForwardRegparm = [&](MedVar V) {
    if (V.Size != TRI.PointerSize)
      return;
    // MOVZX/MOVSX consume the low byte or half of the original
    // parameter. Keep the conversion on the outgoing argument.
    if (V.Kind == MedVar::Temp) {
      const auto Ext = DefSites.find(V);
      if (!Ext.Op || Ext.Ambiguous || Ext.Op->NumInputs != 1 ||
          (Ext.Op->Opcode != NdOp::INT_ZEXT &&
           Ext.Op->Opcode != NdOp::INT_SEXT))
        return;
      V = Ext.Op->Inputs[0];
      if (V.Size != 1 && V.Size != 2)
        return;
    }
    // A backedge to the cold entry gives this word a PHI rather than
    // an entry copy. SSA version -1 on the preheader edge names the
    // unchanged entry register. Bind only that edge: the call still
    // consumes the PHI, including every backedge definition.
    if (ColdPreheader && V.Kind == MedVar::Reg && V.Size == TRI.PointerSize &&
        llvm::is_contained(Convention->AlternateRegisterOrder, V.RegOff)) {
      const auto Site = DefSites.find(V);
      if (Site.Phi && !Site.Ambiguous && !Site.Phi->ExceptionalEntry &&
          Site.Block->StartAddr == Func.Entry &&
          llvm::any_of(Site.Phi->Args, [&](const auto &Arm) {
            const auto &[Pred, Word] = Arm;
            return Pred == ColdPreheader->Id && Word.Kind == MedVar::Reg &&
                   Word.SSAVer < 0 && Word.RegOff == V.RegOff &&
                   Word.Size == V.Size;
          })) {
        PromoteParams.emplace(V.RegOff, V);
        return;
      }
    }
    if (!MayForwardRegparm || !RegparmInput(V))
      return;
    // A subsequent slot may already have required a positional
    // placeholder. Fill that hole instead of adding a second
    // parameter or leaving the entry SSA identity unbound.
    for (MedVar &P : Func.Params) {
      if (P.RegOff == kNoParamReg)
        break;
      if (P.RegOff != V.RegOff)
        continue;
      if (P.Id < 0)
        P.Id = V.Id;
      return;
    }
    V.Kind = MedVar::Param;
    PromoteParams.insert_or_assign(V.RegOff, V);
    if (PromoteOrder.empty())
      PromoteOrder.assign(Convention->AlternateRegisterOrder.begin(),
                          Convention->AlternateRegisterOrder.end());
  };
  // Whether every way into a call brings in \p V either what an earlier call
  // left in register \p Reg or the value that register entered the function
  // with where it carries no parameter, and some way the former: what neither
  // the function nor its caller set for an argument.  A write on any way, a
  // parameter's incoming value or an exceptional entry may set one.  SSA
  // version zero can also name the first real write, which sets one too.
  auto leftOnlyGarbage = [&](const MedVar &V, uint64_t Reg) {
    std::vector<MedVar> Work{V};
    std::set<std::tuple<int, int, int, uint64_t>> Seen;
    bool SawLeftover = false;
    while (!Work.empty()) {
      const MedVar Value = Work.back();
      Work.pop_back();
      if (!Seen.emplace(static_cast<int>(Value.Kind), Value.Id, Value.SSAVer,
                        Value.RegOff)
               .second)
        continue;
      if (callLeftovers().containsForRegister(Value, Reg)) {
        SawLeftover = true;
        continue;
      }
      const auto Site = DefSites.find(Value);
      if (Site.Ambiguous)
        return false;
      if (Site.Phi) {
        if (Site.Phi->ExceptionalEntry)
          return false;
        for (const auto &[Pred, Arm] : Site.Phi->Args)
          Work.push_back(Arm);
        continue;
      }
      if (Value.Kind != MedVar::Reg || Value.SSAVer > 0 ||
          Value.RegOff != Reg || !EntryBlock ||
          (Site.Op &&
           (Site.Block != EntryBlock ||
            !med_calling_conv_detail::isEntryLiveInCopy(*Site.Op, Reg))) ||
          llvm::any_of(Func.Params, [&](const MedVar &Param) {
            return Param.RegOff == Reg;
          }))
        return false;
    }
    return SawLeftover;
  };
  // Whether some way into a call brings in \p V only what an earlier call
  // left in register \p Reg.  A way that brings in a value no definition
  // here names (an exceptional entry, an ambiguous one) shows nothing.
  auto leftGarbageOnSomeWay = [&](const MedVar &V, uint64_t Reg) {
    return leftOnlyByCallsOnSomeWay(V, Reg, callLeftovers(), DefSites);
  };
  size_t VirtualReceiverWork = limits::ir::kMedABIVirtualReceiverWorkBudget;
  auto lookupDefinition = [&](const MedVar &V) { return Definitions.find(V); };
  // A value in an FP/vector register, or its low scalar: `movsd [rsp], xmm9`
  // stores a slice of the register where AArch64's `str d9, [sp]` names it.
  auto holdsFPRegisterValue = [&](const MedVar &V) {
    if (V.Kind == MedVar::Reg)
      return isFPValueReg(V.RegOff);
    const MedOp *Def = V.Kind == MedVar::Temp ? lookupDefinition(V) : nullptr;
    const bool LowSlice = Def && Def->Opcode == NdOp::SUBBYTES &&
                          Def->NumInputs == 2 && Def->Inputs[1].isConst() &&
                          Def->Inputs[1].ConstVal == 0;
    return LowSlice && Def->Inputs[0].Kind == MedVar::Reg &&
           isFPValueReg(Def->Inputs[0].RegOff);
  };
  for (auto &Blk : Func.Blocks) {
    for (size_t OI = 0; OI < Blk.Ops.size(); ++OI) {
      auto &Op = Blk.Ops[OI];
      // A cold path laid out after the epilogue can push arguments below
      // every named local. The stores survive call binding, so both source
      // backends need storage down to the actual entry-relative ESP, not
      // just the lowest named slot. Never size a frame from a relative
      // call-argument offset or a replacement stack.
      if (KernelRegparm && Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
          Op.Inputs[0].Kind == MedVar::Reg &&
          Op.Inputs[0].RegOff == TRI.StackPointer && Op.Inputs[0].Size == 4 &&
          Op.Inputs[1].Size == 4)
        if (auto Off = StackDeltas.query(Op.Inputs[0]);
            Off && *Off < -Func.FrameSize && *Off >= -limits::kMaxFrameSize)
          Func.FrameSize = -*Off;
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;

      MedCallInfo CI;
      CI.BlockId = Blk.Id;
      CI.OpIdx = static_cast<int>(OI);
      CI.IsIndirect = (Op.Opcode == NdOp::INDIR_CALL);
      IntegerLayout = DefaultIntegerLayout;
      IntParamRegs = IntegerLayout.Registers;

      // Carrier projections recorded for deferred insertion before the call.
      std::vector<MedOp> CallLaneOps;
      auto RecordCall = [&] {
        Func.CallInfos.push_back(std::move(CI));
        if (!CallLaneOps.empty())
          Pending.push_back(
              {Blk.Id, static_cast<int>(OI), std::move(CallLaneOps)});
      };

      if (Op.NumInputs >= 1 && Op.Inputs[0].isConst())
        CI.TargetAddr = Op.Inputs[0].ConstVal;

      if (Op.SourceCallHint) {
        const auto &Hint = *Op.SourceCallHint;
        // These are actual operands renamed by SSA and visited by every
        // liveness/propagation pass, not a later physical-register guess.
        std::string SourceABIError;
        const bool Explicit = Hint.Signature.HasExplicitABI;
        const bool Valid =
            !Explicit || (Hint.Signature.Architecture == TheArch &&
                          validateSourceABI(Hint.Signature, SourceABIError));
        const size_t Count = Explicit
                                 ? sourceABIParameters(Hint.Signature).size()
                                 : Hint.Signature.Parameters.size();
        if (Valid &&
            Op.NumInputs ==
                Count + 1 + unsigned(sourceCallRetainsResultStorage(Hint))) {
          CI.SourceCallHint = Op.SourceCallHint;
          if (Hint.Signature.MIPSScalars)
            for (const auto &P : Hint.Signature.MIPSScalars->Scalars)
              CI.ArgReadBytes.push_back(P.Bytes);
          if (Hint.CallKind == SourceCallTypeHint::Kind::Analyst)
            CI.VarArgFixedCount = Hint.AnalystFixedCount;
          CI.StackArgumentsCounted = true;
          CI.TargetAddr = Hint.TargetAddress;
          noteRead(CI.TargetAddr);
          auto Name = FuncNames.find(CI.TargetAddr);
          CI.TargetName =
              !Hint.TargetName.empty() ? Hint.TargetName
              : Name != FuncNames.end()
                  ? Name->second
                  : (kAutoFuncPrefix + llvm::utohexstr(CI.TargetAddr)).str();
          CI.Args.assign(Op.Inputs.begin() + 1,
                         Op.Inputs.begin() + Op.NumInputs);
          Func.CallInfos.push_back(std::move(CI));
          continue;
        }
      }

      noteRead(CI.TargetAddr);
      auto FnIt = FuncNames.find(CI.TargetAddr);
      CI.TargetName =
          FnIt != FuncNames.end()
              ? FnIt->second
              : (kAutoFuncPrefix + llvm::utohexstr(CI.TargetAddr)).str();
      // A single-function projection omits the callee body. The PPC64 ELF
      // entry still identifies the named routine.
      if (FnIt == FuncNames.end() && Img && !CI.IsIndirect &&
          isPowerPC64(TheArch) &&
          Img->PPC64EntryContexts.contains(CI.TargetAddr))
        if (const auto Name = Img->statedFunctionNameAt(CI.TargetAddr);
            !Name.empty())
          CI.TargetName = Name.str();
      // The import owns the prototype and va_list contract. The PowerPC
      // linkers can also publish a function symbol for the PLT stub itself.
      if (Img && !CI.IsIndirect &&
          (CI.TargetName.starts_with(kAutoFuncPrefix) ||
           (isPowerPC(TheArch) && Img->findImportStubAt(CI.TargetAddr))))
        if (std::string Import = importCalleeName(*Img, CI.TargetAddr);
            !Import.empty())
          CI.TargetName = std::move(Import);
      // An ordinary SEH finally CALL uses the checked shared-frame protocol.
      // Its caller's private PUSHes are saved temporaries, not cdecl argument
      // setup. Native lowering supplies its separately proved frame operand.
      // A jump that follows a load of the stack pointer from memory resumes
      // state saved elsewhere, on that state's stack (`gogo<>`, longjmp): it
      // calls no function and passes no argument.
      if (CI.IsIndirect && OI + 1 < Blk.Ops.size() &&
          Blk.Ops[OI + 1].Opcode == NdOp::RETURN &&
          Blk.Ops[OI + 1].Addr == Op.Addr &&
          loadsStackPointerBefore(Blk, OI, TRI)) {
        CI.ArgumentsFromPrototype = true;
        CI.IntegerRegisterArgCount = 0;
        CI.FloatingRegisterArgCount = 0;
        Func.CallInfos.push_back(std::move(CI));
        continue;
      }
      if (SEHReturns) {
        const auto Key = std::make_tuple(Blk.Id, Op.Addr, Op.OriginSeq);
        const auto Finally = SEHReturns->ReturningCalls.find(Key);
        if (Finally != SEHReturns->ReturningCalls.end() &&
            Finally->second == CI.TargetAddr) {
          Func.CallInfos.push_back(std::move(CI));
          continue;
        }
      }
      if (SEHNonlocal) {
        const auto Key = std::make_tuple(Blk.Id, Op.Addr, Op.OriginSeq);
        const auto Finally = SEHNonlocal->find(Key);
        if (Finally != SEHNonlocal->end() && Finally->second == CI.TargetAddr) {
          CI.IntegerRegisterArgCount = 0;
          CI.FloatingRegisterArgCount = 0;
          Func.CallInfos.push_back(std::move(CI));
          continue;
        }
      }
      if (TheArch == Arch::X86 && Fmt == BinaryFormat::COFF &&
          recoverI386RegistrationCookieCall(Func, Blk, OI, TRI, CI)) {
        Func.CallInfos.push_back(std::move(CI));
        continue;
      }
      const auto SEHStackABI =
          SEHStackABIs.find({Blk.Id, Op.Addr, Op.OriginSeq, CI.TargetAddr});
      const bool SEHStackCall = SEHStackABI != SEHStackABIs.end();
      // In a relocatable object EVERY direct call's target operand is a
      // placeholder (0 / the next-instruction-relative encoding); the real
      // callee is named by the branch relocation, and the per-VA callee
      // metadata (arity, FP arity, ...) is keyed by the function ENTRY VA.  A
      // call whose placeholder resolves to VA 0 therefore borrows the metadata
      // of whatever intra-module function happens to sit at offset 0 — fine
      // when the relocation names that very function, but a *false* match when
      // the relocation names an EXTERNAL symbol (a libc `memmove` placeholder-0
      // call would otherwise be assembled with the VA-0 function's arity,
      // truncating its src/n arguments).  Flag that case so the intra-module
      // metadata lookups below are skipped and the external call falls through
      // to the libc-arity handling (the register/stack scans recover its real
      // arguments).
      bool IsRelocExtern = false;
      if (Img &&
          (CI.TargetAddr == 0 || CI.TargetName.starts_with(kAutoFuncPrefix))) {
        const RelocationEntry *Rel = nullptr;
        if (std::string RelName =
                relocCalleeName(*Img, Op.Addr, RelocationSymbols, &Rel);
            !RelName.empty()) {
          // External when the relocation names a different symbol than the one
          // the placeholder target address resolves to (compare underscore-
          // normalized so a Mach-O `_memmove` reloc still matches an
          // intra-module `memmove`).
          // A linked vmlinux can retain .rel[a].text. An automatic
          // label need not match the original name. A defined function
          // symbol at the actual direct target is not an import.
          const bool LocalDefinition =
              (TheArch == Arch::X86 || TheArch == Arch::X64) &&
              !CI.IsIndirect && Img->isELF() && !Img->IsRelocatable &&
              Rel->ELF &&
              Rel->ELF->Source == ELFRelocationSource::SectionTable &&
              Rel->ELF->Symbol && Rel->ELF->Symbol->isDefined() &&
              Rel->ELF->Symbol->isFunction() &&
              Rel->ELF->Symbol->Value == CI.TargetAddr &&
              Img->isCodeAddress(CI.TargetAddr);
          IsRelocExtern =
              !LocalDefinition && stripLeadingUnderscores(CI.TargetName) !=
                                      stripLeadingUnderscores(RelName);
          CI.TargetName = std::move(RelName);
        }
      }

      const bool IsDirectImport =
          !CI.IsIndirect && Img && Img->findImportAt(CI.TargetAddr);
      // The word an indirect call jumps through: the constant slot LowIR
      // canonicalizes an x86 `jmp [rip+slot]` to, or the slot the register
      // it goes through was loaded from, as an AArch64 PLT entry's
      // `ldr x17, [x16, #slot]; br x17` or a -fno-plt call loads it.
      std::optional<va_t> CallSlot =
          CI.IsIndirect ? indirectCallSlot(Func, Op, lookupDefinition)
                        : std::nullopt;
      std::optional<va_t> InitialCallback;
      if (CI.IsIndirect && !CallSlot && Op.NumInputs)
        if (const auto Cached = resolveABICallTarget(
                Blk, OI, Op.Inputs[0], nullptr, TheArch, Img,
                PointerCallees && !PointerCallees->empty() && isMIPS(TheArch)
                    ? &InitialCallback
                    : nullptr);
            Cached && Cached->ThroughSlot)
          CallSlot = Cached->Address;
      // An import's slot names the import, whose ABI applies: a forwarded
      // incoming register need not have a setup write.  Names alone do not
      // prove this identity.
      bool IsIndirectImport = false;
      if (CallSlot && Img)
        if (std::string Name = importCalleeName(*Img, *CallSlot);
            !Name.empty()) {
          CI.TargetName = std::move(Name);
          CI.TargetAddr = *CallSlot;
          IsIndirectImport = true;
        }
      // The call's target is final: the summaries below read it, and the
      // slot.
      noteRead(CI.TargetAddr);
      if (CallSlot)
        noteRead(*CallSlot);
      // The guarded integer callback captured the platform GPRs on its
      // taken edge. A scan of this synthetic block would find no setup.
      if (isPowerPC(TheArch) && Blk.Role == MedBlockRole::PredicatedEffect &&
          CI.IsIndirect &&
          Op.CalleeRegisterArgs == static_cast<int>(IntParamRegs.size()) &&
          Op.CalleeStackArgs == 0 && Op.CalleeVectorArgs == 0 &&
          Op.NumInputs == 1u + Op.CalleeRegisterArgs &&
          !Op.IntegerCallSignature && !Op.ScalarCallSignature &&
          !Op.SourceCallHint) {
        CI.Args.assign(Op.Inputs.begin() + 1, Op.Inputs.begin() + Op.NumInputs);
        CI.IntegerRegisterArgCount = Op.CalleeRegisterArgs;
        for (const MedVar &Arg : CI.Args)
          CI.ArgReadBytes.push_back(Arg.Size);
        Func.CallInfos.push_back(std::move(CI));
        continue;
      }
      if (hasBoundIntegerCallArguments(Op)) {
        // This operand list was bound to an explicit machine signature
        // before SSA, not inferred from the caller's register setup.
        // A complete list at this occurrence need not be a fixed prototype
        // at every other call to the same entry.
        CI.VarArgFixedCount = Op.CalleeVariadicRegisterFrom;
        CI.ArgumentsFromPrototype = true;
        CI.StackArgumentsCounted = true;
        // The verified seventh-argument error callback takes a message,
        // not a signed integer that happens to hold a kernel address.
        if (CI.IsIndirect && TheArch == Arch::X64 && Img &&
            Func.Name == "unlzma" && !Op.Output.Size && Op.NumInputs == 2 &&
            Op.Inputs[1].isConst() && Op.Inputs[1].Size == 8 &&
            Op.Inputs[1].Provenance == ConstantAddressProvenance::Unknown &&
            isLinuxKernelTypeImage(*Img) && !Img->IsRelocatable &&
            formatIntegerArguments(*Img, Op.Inputs[1].ConstVal, false, false,
                                   RelocationSymbols) == 0u)
          Op.Inputs[1].Provenance = ConstantAddressProvenance::DataAddress;
        CI.Args.assign(Op.Inputs.begin() + 1, Op.Inputs.begin() + Op.NumInputs);
        CI.IntegerRegisterArgCount = 0;
        CI.FloatingRegisterArgCount = 0;
        const auto Layout = getTargetRegInfo(TheArch).integerArgumentLayout(
            Img ? Img->abiFormat() : BinaryFormat::Unknown);
        CI.StackArgumentSlotBytes = Layout.SlotBytes;
        for (const auto &Parameter : Op.IntegerCallSignature->Parameters) {
          CI.ArgReadBytes.push_back(Parameter.Bytes);
          if (Parameter.Kind == SourceABICarrierKind::IntegerRegister)
            ++CI.IntegerRegisterArgCount;
          else
            CI.StackArgumentOffsets.push_back(Parameter.StackOffset -
                                              Layout.EntryStackBase);
        }
        if (CallSlot && Img && !Op.Output.Size &&
            arm_guard::isCheckSlot(*Img, *CallSlot) &&
            *Op.IntegerCallSignature == arm_guard::arguments())
          CI.SourceCalleeType =
              NdType::makeFunc(NdType::makeVoid(), {NdType::makeInt(4, false)});
        // Fixed signatures bypass the setup scan below. A live-in can
        // still have its only use in a push, before its register is
        // repurposed for a different outgoing operand. Only the consumed
        // stack words have this evidence, never a nearby padding push.
        if (MayBindWord && !CI.StackArgumentOffsets.empty())
          for (auto [I, P] :
               llvm::enumerate(Op.IntegerCallSignature->Parameters))
            if (P.Kind == SourceABICarrierKind::Stack &&
                P.Bytes == TRI.PointerSize)
              ForwardRegparm(CI.Args[I]);
        // An unprototyped indirect call cannot express the kernel's
        // regparm convention. A direct binding of all the input words
        // in that order carries enough information for a fixed pointer.
        // For a wide integer result require both EAX and EDX projections;
        // an eight-byte temporary alone need not be a scalar result.
        if (KernelRegparm && CI.IsIndirect && !Op.SourceCallHint &&
            !CI.Args.empty() &&
            (!Op.Output.Size || Op.Output.Size == 4 ||
             (Op.Output.Size == 8 && CI.VarArgFixedCount < 0 &&
              Op.RegisterContract == CallRegisterContract::Platform &&
              !Op.CalleeFloatReturnBytes && !Op.RegisterReturnFields &&
              countSplitIntegerReturnWords(Blk, OI, TRI) == 2)) &&
            (i386LinuxWordRegparm(Img, Op, CI.Args.size()) ||
             llvm::all_of(
                 llvm::enumerate(Op.IntegerCallSignature->Parameters),
                 [&](const auto &Item) {
                   const auto &P = Item.value();
                   const auto Index = Item.index();
                   const auto &Regs = Convention->AlternateRegisterOrder;
                   if (P.Bytes != 4)
                     return false;
                   if (Index < Regs.size())
                     return P.Kind == SourceABICarrierKind::IntegerRegister &&
                            P.Register == Regs[Index];
                   return P.Kind == SourceABICarrierKind::Stack &&
                          P.StackOffset ==
                              Layout.EntryStackBase +
                                  (Index - Regs.size()) * Layout.SlotBytes;
                 })))
          CI.SourceCalleeType = NdType::makeFunc(
              Op.Output.Size ? NdType::makeInt(Op.Output.Size, false)
                             : NdType::makeVoid(),
              std::vector<TypeRef>(CI.Args.size(), NdType::makeInt(4, false)));
        Func.CallInfos.push_back(std::move(CI));
        continue;
      }
      // These complete header operands were bound before SSA. Recovering
      // them again from local setup would lose untouched forwarding inputs.
      if (Op.ScalarCallSignature &&
          Op.NumInputs == Op.ScalarCallSignature->Scalars.size() + 1) {
        CI.StackArgumentsCounted = true;
        CI.Args.assign(Op.Inputs.begin() + 1, Op.Inputs.begin() + Op.NumInputs);
        for (const auto &Parameter : Op.ScalarCallSignature->Scalars)
          CI.ArgReadBytes.push_back(Parameter.Bytes);
        Func.CallInfos.push_back(std::move(CI));
        continue;
      }
      if (Op.CalleeFloatReturnBytes && Op.CalleeRegisterArgs == 0 &&
          Op.CalleeStackArgs == 0 && Op.CalleeVectorArgs >= 0 &&
          Op.NumInputs == 1u + Op.CalleeVectorArgs) {
        CI.Args.assign(Op.Inputs.begin() + 1, Op.Inputs.begin() + Op.NumInputs);
        CI.IntegerRegisterArgCount = 0;
        CI.FloatingRegisterArgCount = Op.CalleeVectorArgs;
        for (unsigned I = 1; I < Op.NumInputs; ++I)
          CI.ArgReadBytes.push_back(Op.vectorArgumentWidth(I));
        Func.CallInfos.push_back(std::move(CI));
        continue;
      }
      if (Op.X87ImportArguments && Op.X87ArgumentInput &&
          Op.X87ArgumentInput + Op.X87ImportArguments <= Op.NumInputs) {
        // This call has no ordinary argument bank. Do not scan incidental
        // spills or promote live integer registers to the caller's parameters.
        for (unsigned K = 0; K < Op.X87ImportArguments; ++K)
          CI.Args.push_back(Op.Inputs[Op.X87ArgumentInput + K]);
        CI.StackArgumentsCounted = true;
        Func.CallInfos.push_back(std::move(CI));
        continue;
      }
      // The routine the function-pointer variable an indirect call goes
      // through starts at: the call passes its arguments, but takes neither
      // its name nor its contract (PointerVariableCallee).  An import's slot
      // the loader starts at this image's own routine, as a PLT slot of a
      // symbol the image defines, passes that routine's arguments too.
      const PointerVariableCallee *VariableCallee = nullptr;
      if (CallSlot && PointerCallees)
        if (const auto Callee = PointerCallees->find(*CallSlot);
            Callee != PointerCallees->end() &&
            (!IsIndirectImport || Callee->second.LocalEntry != InvalidVA))
          VariableCallee = &Callee->second;
      if (InitialCallback && PointerCallees)
        if (const auto Callee = PointerCallees->find(*InitialCallback);
            Callee != PointerCallees->end() &&
            Callee->second.LocalEntry != InvalidVA) {
          VariableCallee = &Callee->second;
          noteRead(*InitialCallback);
        }
      // So does a call to the stub that jumps through such a slot, as a
      // shared object's `b g@plt` reaches the g it defines.
      if (IsDirectImport && PointerCallees)
        if (const Import *Imp = Img->findImportAt(CI.TargetAddr);
            Imp && Imp->IATAddr)
          if (const auto Callee = PointerCallees->find(Imp->IATAddr);
              Callee != PointerCallees->end() &&
              Callee->second.LocalEntry != InvalidVA)
            VariableCallee = &Callee->second;
      // The program may store another routine in a variable it can write, one
      // that reads what the first ignores.  What that one takes is then the
      // least the call passes (LowToMedConverter::MayCallAnotherRoutine).
      const bool MayCallAnother =
          CI.IsIndirect && !IsIndirectImport && VariableCallee && Img &&
          VariableCallee->LocalEntry != InvalidVA &&
          (!CallSlot ||
           !Img->readOnlyAfterRelocations(*CallSlot, Img->getPointerSize()));

      // An external placeholder collision, indirect call or import keeps its
      // existing output here (promoteFloatCallResult).
      if (!SEHStackCall && !CI.IsIndirect && !IsRelocExtern &&
          !IsDirectImport && CalleeFPReturnSize)
        if (auto SizeIt = CalleeFPReturnSize->find(CI.TargetAddr);
            SizeIt != CalleeFPReturnSize->end())
          if (promoteFloatCallResult(Func, Blk, OI, SizeIt->second, TheArch,
                                     &FreshId)) {
            BoundFPResult = true;
            Definitions.invalidate();
            StackDeltas.invalidate();
            if (PushedWords)
              PushedWords->invalidate();
            DefinedValues.clear();
            DefinedValuesBuilt = false;
            LeftByCalls.reset();
          }

      const Section *TargetSection =
          !CI.IsIndirect && Img ? Img->getSectionFor(CI.TargetAddr) : nullptr;
      const bool IsObjCMessageStub =
          TargetSection && Img->isMachO() &&
          TargetSection->Name == section_names::macho::ObjCStubs;
      // The integer arguments the call's summary counts, where it counts
      // them: a prototype's (importPrototypeArguments, LowToMed).
      // A stack-only import prototype on i386 publishes its stack count
      // without a register count. That is still its complete integer ABI;
      // an unknown import has neither summary.
      const bool IntegerSummary =
          (Op.CalleeRegisterArgs >= 0 ||
           (Convention && Convention->RegparmOnlyForInternalCalls &&
            Op.CalleeStackArgs >= 0)) &&
          Op.CalleeVectorSlots == 0 && Op.CalleeVectorArgs <= 0;
      const bool SummarizedVariadicVectors = Op.CalleeVariadicRegisterFrom >= 0;
      // An import whose prototype the user declares takes what that prototype
      // declares, as its summary counts it, not what the tables give a
      // routine of its name: through its stub, its slot, or a variable that
      // points to it.
      const bool PrototypeArguments =
          IntegerSummary && PrototypeArgumentCallees &&
          (PrototypeArgumentCallees->count(CI.TargetAddr) ||
           (CallSlot && PrototypeArgumentCallees->count(*CallSlot)));
      const bool PatchedCallee =
          Img && Img->functionHasBytePatch(CI.TargetAddr);
      const auto *Logger = !CI.IsIndirect && !IsDirectImport &&
                                   !IsRelocExtern && !PrototypeArguments &&
                                   !Op.SourceCallHint &&
                                   Op.CalleeVariadicFrom < 0
                               ? x86LinuxLogger(Img, CI.TargetAddr)
                               : nullptr;
      // The literal supplied every operand before SSA, including any
      // forwarded inputs. Scanning the callee's register-save area first
      // would promote unused RCX/R8/R9 into the caller's parameter list.
      // Replacing only the call arguments afterwards cannot undo that.
      if (Logger && TheArch == Arch::X64 && Op.ExactArguments) {
        CI.StackArgumentsCounted = true;
        CI.Args.assign(Op.Inputs.begin() + 1, Op.Inputs.begin() + Op.NumInputs);
        CI.VarArgFixedCount = Logger->FixedCount;
        CI.SourceCalleeType =
            x86LinuxLoggerType(*Logger, Img->getPointerSize());
        RecordCall();
        continue;
      }
      // Variadic i386 functions use cdecl even in a regparm kernel.
      // Their fixed prefix is not an upper bound on outgoing stack slots.
      const int VariadicFrom = Logger && TheArch == Arch::X86
                                   ? Logger->FixedCount
                                   : Op.CalleeVariadicFrom;
      const bool HeaderVariadic = VariadicFrom >= 0;
      std::optional<libc::LibCArity> ExternalArity;
      if (!PatchedCallee && !PrototypeArguments &&
          (!CI.IsIndirect || IsIndirectImport))
        ExternalArity = libc::libcArityForSymbol(
            CI.TargetName, LibC, getTargetRegInfo(TheArch).PointerSize);
      else if (!PatchedCallee && !PrototypeArguments && VariableCallee &&
               !VariableCallee->ImportName.empty())
        ExternalArity =
            libc::libcArityForSymbol(VariableCallee->ImportName, LibC,
                                     getTargetRegInfo(TheArch).PointerSize);
      // An import the tables do not know, whose prototype the program's types
      // declare, or whose stdcall thunk spells its argument bytes, publishes
      // the integer arguments it takes in its summary
      // (importPrototypeArguments, LowToMed): the call passes exactly those, as
      // one the tables know does, and no register it happens to hold, through
      // its slot or through the thunk an import library links (MinGW's
      // `_NlsValidateLocale@8`).
      if (!HeaderVariadic && !ExternalArity &&
          (IsIndirectImport || IsDirectImport || PrototypeArguments) &&
          IntegerSummary &&
          (PatchedCallee || PrototypeArguments ||
           !boundedLibcArgumentCount(Img, CI.TargetName))) {
        libc::LibCArity Declared;
        Declared.IntArgs =
            std::max<int>(Op.CalleeRegisterArgs, Op.CalleeStackArgs);
        ExternalArity = Declared;
      }

      if (HeaderVariadic)
        ExternalArity.reset();

      // The callee's integer register-argument count, if it is a known direct
      // intra-module target; -1 when unknown (external / indirect).  Used to
      // bound how many incoming registers a forwarder passes through.
      int CalleeRegArgs = -1;
      if (!CI.IsIndirect && !IsRelocExtern && !IsDirectImport &&
          CalleeRegArity) {
        auto AIt = CalleeRegArity->find(CI.TargetAddr);
        if (AIt != CalleeRegArity->end())
          CalleeRegArgs = AIt->second;
      }
      const int DirectRegisterArguments = CalleeRegArgs;
      // A variable this image's routine starts at passes that routine's.  The
      // call of a function that only forwards the arguments it is entered
      // with passes the function's own, which its read summary gives it
      // (forwarderEntryReads).  A jump hands on the stack the function was
      // entered with too.  A call it returns from has a frame of its own
      // below that: it hands on the registers, and on the stack what the
      // function stores there.
      const bool Forwards = ForwardsIndirectly && CI.IsIndirect;
      const bool ForwardsByJump = Forwards && OI + 1 < Blk.Ops.size() &&
                                  Blk.Ops[OI + 1].Opcode == NdOp::RETURN &&
                                  Blk.Ops[OI + 1].Addr == Op.Addr;
      const va_t VariableEntry = VariableCallee   ? VariableCallee->LocalEntry
                                 : ForwardsByJump ? Func.Entry
                                                  : InvalidVA;
      if (VariableEntry != InvalidVA)
        noteRead(VariableEntry);
      if (VariableEntry != InvalidVA && CalleeRegArity)
        if (auto AIt = CalleeRegArity->find(VariableEntry);
            AIt != CalleeRegArity->end())
          CalleeRegArgs = AIt->second;
      // The registers a forwarding call hands on: the function's own.
      int HandedOnRegisters = 0;
      if (Forwards && !ForwardsByJump && !VariableCallee && CalleeRegArity) {
        noteRead(Func.Entry);
        if (auto AIt = CalleeRegArity->find(Func.Entry);
            AIt != CalleeRegArity->end())
          HandedOnRegisters = AIt->second;
      }
      // A direct callee with its own register order takes its register
      // arguments in that order.  One that takes Go's takes the rest as Go
      // passes them (goRegisterArgumentLayout).
      bool GoArgumentLayout = false;
      if (!CI.IsIndirect && !IsRelocExtern && !IsDirectImport && CalleeIntRegs)
        if (auto RIt = CalleeIntRegs->find(CI.TargetAddr);
            RIt != CalleeIntRegs->end() && !RIt->second.empty()) {
          IntegerLayout.Registers = RIt->second;
          if (const std::optional<IntegerArgumentLayout> Go =
                  goRegisterArgumentLayout(TheArch, RIt->second)) {
            IntegerLayout = *Go;
            GoArgumentLayout = true;
          }
          IntParamRegs = IntegerLayout.Registers;
          CI.ArgumentsInCalleeRegisterOrder = true;
        }
      // A mapped, non-variadic routine in a linked i386 kernel is not
      // a cdecl import merely because this unit did not select its body.
      // Retain an explicit callee layout; otherwise use the same regparm
      // bank as entry recovery. Variadic routines still use stack slots.
      const bool LocalRegparm = KernelRegparm && !CI.IsIndirect &&
                                !IsRelocExtern && !IsDirectImport &&
                                !PrototypeArguments && !HeaderVariadic &&
                                !libc::varArgFixedCount(CI.TargetName, LibC) &&
                                Img->isCodeAddress(CI.TargetAddr);
      if (LocalRegparm && !CI.ArgumentsInCalleeRegisterOrder) {
        IntegerLayout.Registers = Convention->AlternateRegisterOrder;
        IntParamRegs = IntegerLayout.Registers;
        CI.ArgumentsInCalleeRegisterOrder = true;
      }
      // An indirect call into Go code by the internal ABI takes its
      // arguments in Go's registers, integer and floating, whatever the
      // platform's convention: compiled code's (CallRegisterContract::
      // GoInternal), and a call Go assembly makes through a func value
      // (callsThroughFuncValue), as reflection's call helpers load them.
      // Its stack arguments sit where Go's stack ABI puts them, with no
      // shadow space below.
      bool GoRegisterCall = false;
      if (CI.IsIndirect && Img &&
          goIndirectCallTakesGoRegisters(*Img, Func, Blk, OI)) {
        GoRegisterCall = true;
        IntegerLayout = goRegisterArgumentLayout(TheArch);
        IntParamRegs = IntegerLayout.Registers;
        CI.ArgumentsInCalleeRegisterOrder = true;
      }
      // Go assembly passes a func value only what it sets in Go's registers.
      // The values it was entered with, which it takes in the platform's
      // order, sit in Go's by chance: they are no arguments it passes on, as
      // compiled Go code's own parameters are.
      const bool GoAssemblyFuncValueCall =
          GoRegisterCall && !usesGoRegisterArguments(*Img, Func.Entry);
      // Before the internal ABI an indirect call into Go code passes every
      // argument on the stack, a floating one too, and nothing in a register
      // (goIndirectCallTakesStackArguments).  By the platform's positions a
      // call through a func value passed whatever RDI and RSI held, the
      // closure in RDX and the goroutine the stack check left in RCX.
      const bool GoStackIndirectCall =
          CI.IsIndirect && Img &&
          goIndirectCallTakesStackArguments(*Img, Func, Blk, OI);
      if (GoStackIndirectCall) {
        IntegerLayout = goStackArgumentLayout(TheArch);
        IntParamRegs = IntegerLayout.Registers;
        CI.ArgumentsInCalleeRegisterOrder = true;
      }

      // The callee's full integer-argument count (register + stack), for
      // bounding a tail-call forwarder's passed-through stack arguments.
      int CalleeArgs = -1;
      if (!CI.IsIndirect && !IsRelocExtern && !IsDirectImport &&
          CalleeTotalArity) {
        auto AIt = CalleeTotalArity->find(CI.TargetAddr);
        if (AIt != CalleeTotalArity->end())
          CalleeArgs = AIt->second;
      }
      if (VariableEntry != InvalidVA && CalleeTotalArity)
        if (auto AIt = CalleeTotalArity->find(VariableEntry);
            AIt != CalleeTotalArity->end())
          CalleeArgs = AIt->second;
      const bool UseVariableArity =
          VariableEntry != InvalidVA && CalleeRegArgs >= 0 && CalleeArgs >= 0;
      // What the first routine of a variable names stays what a variadic one
      // names, however many registers the call passes beyond it.
      const int FirstRegisters = CalleeRegArgs;
      const auto NamedRegisters = [&] {
        return UseVariableArity && MayCallAnother ? FirstRegisters
                                                  : CalleeRegArgs;
      };
      const auto PassesAtLeast = [&](int Registers) {
        CalleeRegArgs = std::max(CalleeRegArgs, Registers);
        CalleeArgs = std::max(CalleeArgs, CalleeRegArgs);
      };
      if (UseVariableArity && MayCallAnother)
        PassesAtLeast(Op.CalleeRegisterArgs);
      // A prototyped import's argument positions, as its summary counts them
      // (MedOp::CalleeStackArgs), bound a forwarder's however it reaches the
      // import: through a stub, or through the slot as a thunk jumps.
      const bool ImportStackArgs = CalleeArgs < 0 && Op.CalleeStackArgs > 0;
      if (ImportStackArgs)
        CalleeArgs = Op.CalleeStackArgs;

      // Executable import veneers can also appear in Callee*Arity as tiny
      // discovered functions.  Their apparent live-in set is not the imported
      // function's signature (an AArch64 stub seems to consume x0-x7), so a
      // curated external signature must override that synthetic arity.  It
      // also lets a compiler-generated helper pass an incoming exception
      // object straight through without an explicit register write.
      const bool UseExternalArity =
          !SEHStackCall && ExternalArity.has_value() &&
          (IsDirectImport || IsRelocExtern || CalleeRegArgs < 0);
      // A PLT stub and a function-pointer variable borrow the local
      // routine's argument counts above. Its variadic bit tells us whether
      // that same total is only an open bound. Keep the runtime target.
      const va_t VariadicEntry =
          UseVariableArity || CI.IsIndirect ? VariableEntry : CI.TargetAddr;
      bool OpenVariadicArity = false;
      if (VariadicEntry != InvalidVA && !UseExternalArity && CalleeIsVariadic)
        if (const auto VIt = CalleeIsVariadic->find(VariadicEntry);
            VIt != CalleeIsVariadic->end())
          OpenVariadicArity = VIt->second;
      // A variadic import's summary describes the fixed register prefix,
      // not a complete list. An explicit local declaration overrides the
      // library tables, as it did when choosing ExternalArity above.
      CI.ArgumentsFromPrototype =
          UseExternalArity &&
          (PrototypeArguments || !libc::varArgFixedCount(CI.TargetName, LibC));
      if (UseExternalArity) {
        // Where only internal functions take regparm register arguments, an
        // external call passes everything on the stack.  Do not promote
        // scratch register values to caller parameters merely because the
        // external function's total arity is known.
        CalleeRegArgs = Convention && Convention->RegparmOnlyForInternalCalls &&
                                !LocalRegparm
                            ? 0
                            : std::min(ExternalArity->IntArgs,
                                       static_cast<int>(IntParamRegs.size()));
        CalleeArgs = ExternalArity->IntArgs;
        if (PrototypeArguments) {
          CalleeRegArgs = Op.CalleeRegisterArgs;
          CalleeArgs = std::max<int>(Op.CalleeRegisterArgs, Op.CalleeStackArgs);
        }
      }
      if (HeaderVariadic) {
        CalleeRegArgs = Convention && Convention->RegparmOnlyForInternalCalls
                            ? 0
                            : std::min<int>(VariadicFrom, IntParamRegs.size());
        CalleeArgs = VariadicFrom;
      }
      // A base AAPCS scalar libm signature starts with its FP operands.
      // Count physical words, not scalars, for the register and stack scans.
      const bool ExternalRoutine =
          (IsDirectImport || IsRelocExtern || IsIndirectImport) &&
          (!VariableCallee || VariableCallee->LocalEntry == InvalidVA);
      int CoreFPWords = 0;
      if (UseExternalArity && (ExternalArity->FpIsFloat || ExternalRoutine) &&
          Img && Convention && Convention->ExternalFloatsInCoreRegisters &&
          Convention->ExternalFloatsInCoreRegisters(*Img))
        CoreFPWords = libc::aapcs32FloatingArgumentWords(*ExternalArity);
      const bool CoreRegisterFloats = CoreFPWords != 0;
      if (CoreRegisterFloats) {
        CalleeArgs = ExternalArity->IntArgs + CoreFPWords;
        CalleeRegArgs =
            std::min(CalleeArgs, static_cast<int>(IntParamRegs.size()));
      }

      // A checked direct PE32 rethrow takes exactly two stack words. Its
      // source call receipt owns that ABI even without a symbol-name map;
      // current SSA stores still own the values recovered below.
      const auto Registration = TheArch == Arch::X86
                                    ? registrationCallABI(Func, Blk, Op)
                                    : std::nullopt;
      const bool RuntimeThrow = Registration && Registration->RuntimeThrow;
      // Checked private registration callees take no incoming words unless
      // the runtime-throw protocol supplies its exact two-word stack ABI.
      // Local object stores cannot become arguments to a private callee.
      // Capture, resume and local-unwind protocols likewise own their arity.
      const bool RegistrationStackCall =
          Registration && !Registration->BorrowsECX;
      const bool CheckedStackCall = RegistrationStackCall || SEHStackCall;
      if (CheckedStackCall) {
        CalleeRegArgs = 0;
        CalleeArgs = SEHStackCall ? SEHStackABI->second : RuntimeThrow ? 2 : 0;
      }
      // Checked ordinary members and constructors own exactly one ECX
      // receiver plus their proved scalar stack words. Other live registers
      // cannot extend that physical contract.
      const bool RegistrationObjectCall =
          Registration && Registration->BorrowsECX;
      if (RegistrationObjectCall) {
        IntegerLayout.Registers = Registration->integerArgumentRegisters();
        IntParamRegs = IntegerLayout.Registers;
        CI.ArgumentsInCalleeRegisterOrder = true;
        CalleeRegArgs = 1;
        CalleeArgs = 1 + Registration->ScalarStackWords;
      }

      // Before Go's internal ABI a Go callee takes every argument on the
      // stack, no more words than its record gives arguments and results,
      // which bounds the list as a declaration does.  The callee's own
      // recovery says it does (MedFunc::StackArgumentsOnly): a stub that
      // takes its operands in registers, as Go 1.16's panicIndex takes AX and
      // CX, does not.
      // Assembly whose record gives no size, as Windows'
      // `externalthreadhandler` declared `$0`, takes the words its own
      // recovery reads.  A block split off a function's interior has no
      // record: the frame it reads is its function's own, no argument.
      std::optional<uint32_t> GoFrameBytes;
      const bool GoStackCallee = !CI.IsIndirect && !CheckedStackCall &&
                                 !RegistrationObjectCall && Img &&
                                 StackArgumentCallees &&
                                 StackArgumentCallees->count(CI.TargetAddr);
      if (GoStackCallee)
        GoFrameBytes = goFrameArgumentBytes(*Img, CI.TargetAddr);
      const bool GoStackCall =
          GoStackCallee &&
          (GoFrameBytes ||
           (CalleeArgs >= 0 && goRecordsFunction(*Img, CI.TargetAddr)));
      if (GoStackCall) {
        IntegerLayout = goStackArgumentLayout(TheArch);
        IntParamRegs = IntegerLayout.Registers;
        CalleeRegArgs = 0;
        // The callee's own recovery counts the arguments it reads; the rest
        // of the words its record gives are its results.
        // A record of four bytes, one int32, is one word of arguments.
        if (GoFrameBytes) {
          const int FrameWords =
              static_cast<int>((*GoFrameBytes + IntegerLayout.SlotBytes - 1) /
                               IntegerLayout.SlotBytes);
          CalleeArgs =
              CalleeArgs >= 0 ? std::min(CalleeArgs, FrameWords) : FrameWords;
        }
        // A result is no argument: a callee whose results are known takes
        // the words before them, whatever its own recovery passes on in a
        // jump to the routine that returns them.
        if (const int Arguments = StackArgumentCallees->at(CI.TargetAddr);
            Arguments >= 0)
          CalleeArgs =
              CalleeArgs >= 0 ? std::min(CalleeArgs, Arguments) : Arguments;
        CI.ArgumentsFromPrototype = true;
        CI.ArgumentsInCalleeRegisterOrder = true;
      }

      // Apple/Darwin AArch64 passes EVERY variadic argument on the stack
      // (unlike AAPCS64/Linux, which fills x0-x7 first).  For a known-variadic
      // libc callee (the printf/scanf family, ...) the outgoing stores at
      // [call_sp + k*8] are therefore the call's arguments right after the
      // fixed prefix -- argument (NumFixed + k), NOT (NumRegArgSlots + k).
      // Mapping them past the 8 register slots leaves args [NumFixed, 8) as
      // gaps, and the first-gap assembly cutoff then drops every variadic
      // argument (printf("%d", x) loses x and prints a stack garbage value).
      // x86-64 passes the leading varargs in registers (no bug), as does Linux
      // AAPCS64, so this is gated to known-variadic direct calls of
      // conventions that pass every variadic argument on the stack.
      const bool VariadicOnStack =
          Convention && Convention->VariadicArgumentsOnStack;
      int DarwinVarArgBase = -1;
      if (VariadicOnStack && !PatchedCallee) {
        if (!CI.IsIndirect) {
          llvm::StringRef Bare = stripLeadingUnderscores(CI.TargetName);
          if (unsigned NF = libc::varArgFixedCount(Bare, LibC); NF > 0)
            DarwinVarArgBase = static_cast<int>(NF);
        }
        // A user-defined intra-module variadic callee (detected by
        // detectVariadicForwarders) follows the same Darwin convention: its
        // fixed prefix is the register-argument count, after which every
        // variadic argument is stack-passed.
        if (DarwinVarArgBase < 0 && CalleeRegArgs >= 0 && OpenVariadicArity)
          DarwinVarArgBase = NamedRegisters();
      }
      // Indirect call through a function pointer that provably holds a known
      // variadic intra-module function (`double (*fp)(int,...) = dsum;
      // fp(...)`). Such a callee has no direct call site to drive the
      // cross-function variadic recovery (finalizeVariadicCallees), so the call
      // site otherwise passes the FP/stack varargs in registers (the
      // FP-register scan even mistakes the last `fmov d0` leftover for an
      // argument) while the callee reads them off the stack -> garbage. Resolve
      // the target and, when it is a known variadic function, drive the SAME
      // Darwin variadic stack handling as a direct call: DarwinVarArgBase = the
      // fixed register-argument prefix suppresses the spurious FP-register scan
      // and routes every vararg through the stack scan, after which the
      // indirect-variadic block below marks the fixed prefix so the emitter
      // declares a variadic signature.
      if (VariadicOnStack && CI.IsIndirect && DarwinVarArgBase < 0 &&
          CalleeRegArity && CalleeIsVariadic && Op.NumInputs >= 1) {
        va_t Resolved = resolveIndirectTargetAddr(
            Blk, static_cast<int>(OI), Op.Inputs[0], 0, &SpillContext);
        if (Resolved) {
          noteRead(Resolved);
          auto VIt = CalleeIsVariadic->find(Resolved);
          auto AIt = CalleeRegArity->find(Resolved);
          if (VIt != CalleeIsVariadic->end() && VIt->second &&
              AIt != CalleeRegArity->end() && AIt->second >= 0)
            DarwinVarArgBase = AIt->second;
        }
      }

      int MaxArgs = limits::kMaxCallArgs;
      std::vector<MedVar> Found(MaxArgs);
      std::vector<bool> FoundMask(MaxArgs, false);
      std::bitset<limits::kMaxCallArgs> EntryCopies;
      // A callee-read summary publishes its register uses before SSA. Those
      // reaching operands survive propagation and call clobbers; scanning the
      // physical registers again cannot replace them by incoming parameters
      // or discard an unknown value that the callee still reads.
      // A dispatcher's call counts the registers the function set before it
      // (LowToMed), which a forwarder's callers did.
      const bool SummarizedIntegerOperands =
          Convention && Convention->RegisterArgumentsFromCalleeSummary &&
          IntegerSummary && HandedOnRegisters == 0 &&
          Op.CalleeRegisterArgs <= static_cast<int>(IntParamRegs.size()) &&
          Op.NumInputs >= 1u + Op.CalleeRegisterArgs;
      if (SummarizedIntegerOperands)
        CalleeRegArgs = Op.CalleeRegisterArgs;
      // A summary that also lists floating arguments, each in the next
      // vector register (System V), still counts the integer ones: the call
      // sets no integer register past them, though the callee's own recovery
      // took more as forwarded parameters (a register it passes on untouched
      // to a variadic call).  Those take zero, before the floating arguments
      // that follow them.
      int ZeroedRegArgs = -1;
      if (!SummarizedIntegerOperands && Convention &&
          Convention->RegisterArgumentsFromCalleeSummary &&
          Convention->VectorArgumentsFromCalleeSummary &&
          !Convention->PositionalArgumentSlots && Op.CalleeRegisterArgs >= 0 &&
          Op.CalleeVectorSlots == 0 && Op.CalleeVectorArgs > 0 &&
          CalleeRegArgs > Op.CalleeRegisterArgs) {
        ZeroedRegArgs = CalleeRegArgs;
        CalleeRegArgs = Op.CalleeRegisterArgs;
      }
      // Slots filled by the stack-store scan (vs the register scan).  On i386 a
      // stack-argument slot index can fall into the integer-register slot range
      // (0,1) when the callee takes no integer register argument but does take
      // floating-point register arguments; such slots must be assembled as
      // stack arguments (after the FP arguments), not as register arguments.
      std::vector<bool> FromStackScan(MaxArgs, false);
      // A call through a function-pointer variable whose arguments include
      // floating ones has them all bound, each in its register (LowToMed).
      const bool BoundVectorOperands =
          UseVariableArity && MayCallAnother && !OpenVariadicArity &&
          Convention && Convention->VectorArgumentsFromCalleeSummary &&
          Op.CalleeRegisterArgs >= 0 && !SummarizedVariadicVectors &&
          (Op.CalleeVectorSlots || Op.CalleeVectorArgs > 0) &&
          Op.CalleeRegisterArgs <= static_cast<int>(IntParamRegs.size()) &&
          Op.NumInputs >= 1u + Op.CalleeRegisterArgs +
                              std::max<int>(Op.CalleeVectorArgs, 0);
      // So has a call to a positional routine that takes floating ones.  The
      // integer register that shares such a position, the caller's own
      // parameter perhaps (`double f(double a, int b) { return g(a, b *
      // 2.5); }` holds b there), is no argument.
      const bool BoundPositions =
          Convention && Convention->PositionalArgumentSlots &&
          Op.CalleeVectorSlots && !CI.ArgumentsInCalleeRegisterOrder &&
          HandedOnRegisters == 0 && Op.CalleeRegisterArgs >= 0 &&
          Op.CalleeRegisterArgs <= static_cast<int>(IntParamRegs.size()) &&
          Op.NumInputs >= 1u + Op.CalleeRegisterArgs;
      // The checked prefix and proven register tail already passed through
      // SSA. Keep those values when no setup write exists in this block.
      if (HeaderVariadic || SummarizedIntegerOperands || BoundVectorOperands ||
          BoundPositions)
        for (int K = 0;
             K < Op.CalleeRegisterArgs && K < MaxArgs && K + 1 < Op.NumInputs;
             ++K) {
          Found[K] = Op.Inputs[K + 1];
          FoundMask[K] = true;
        }

      // i386 passes arguments in a parameter register (ECX/EDX) only for the
      // internal regparm convention clang gives a *directly*-called static
      // function.  An indirect call goes through a function-pointer type, which
      // always uses standard cdecl (every argument on the stack), so a
      // parameter register live at the call — e.g. the ECX index of `call
      // *tab[ecx*4]` — is not an argument; recover such calls purely from their
      // stack stores.
      //
      // A call to a function that takes no register argument is plain cdecl
      // too: an external routine (a libc `memcpy` named by a branch
      // relocation), a cdecl function of the image (no register argument but
      // some on the stack; a forwarder's promoted registers count after the
      // two-pass recovery), or a linked import (a PLT entry or an IAT slot),
      // whether or not its signature is known, wherever imports cannot be
      // __fastcall, as a variadic one never is.  Its live integer argument
      // registers are scratch, which would shift every stack argument up a
      // slot (`__fprintf_chk(stream, 2, fmt, ...)` passed the ECX and EDX an
      // earlier block left before its stream), and a forwarder passes none of
      // its own on to it.
      const bool RegparmOnly =
          Convention && Convention->RegparmOnlyForInternalCalls;
      const bool StackOnlyImport =
          IsDirectImport && Img && Convention &&
          (!Convention->ImportsMayTakeRegisterArguments ||
           !Convention->ImportsMayTakeRegisterArguments(*Img) ||
           importIsVariadic(*Img, CI.TargetAddr));
      // With the caller selected alone, the local print wrapper has no
      // inferred arity. The checked stack list still excludes ECX and EDX.
      const bool LocalPrint =
          TheArch == Arch::X86 && Img && CalleeRegArgs < 0 && !CI.IsIndirect &&
          !IsDirectImport && !IsRelocExtern && !Op.SourceCallHint &&
          !IntegerSummary && !PrototypeArguments && !Registration &&
          !SEHStackCall && !HeaderVariadic && !ExternalArity &&
          med_variadic_detail::win32PrintForwarder(*Img, CI.TargetAddr);
      const bool StackOnlyCall = CheckedStackCall || GoStackCall ||
                                 LocalPrint ||
                                 (RegparmOnly && !CI.IsIndirect &&
                                  ((CalleeRegArgs == 0 && CalleeArgs > 0) ||
                                   IsRelocExtern || StackOnlyImport));
      const bool RegArgsApply =
          !CheckedStackCall && !LocalPrint && !(RegparmOnly && CI.IsIndirect);
      // A stack-only call takes no integer register argument; its floating
      // arguments are another question (an internal function taking only
      // XMM arguments has no integer register argument).
      const bool IntRegArgsApply = RegArgsApply && !StackOnlyCall;

      // An omitted i386 callee may have no signature. Keep the actual
      // setup positions, not the entry self-copies found by the same
      // scan. Restoring ECX from a saved copy after a call is real setup
      // even when propagation names the original ECX again.
      llvm::SmallVector<int, 3> RegparmSetup;
      if (LocalRegparm && CalleeRegArgs < 0 &&
          IntParamRegs == Convention->AlternateRegisterOrder)
        RegparmSetup.assign(IntParamRegs.size(), -1);
      bool BeforeString = false;
      if (IntRegArgsApply)
        for (int J = static_cast<int>(OI) - 1; J >= 0; --J) {
          auto &Prev = Blk.Ops[J];
          bool IsCall = endsCallArgumentSetup(Prev, /*RegistersOnly=*/true);
          if (IsCall && LocalRegparm && Prev.Opcode == NdOp::INTRINSIC) {
            const auto Effect = i386SetupEffect(Prev);
            if (Effect == I386Setup::Preserved)
              IsCall = false;
            else if (Effect == I386Setup::String &&
                     IntParamRegs == Convention->AlternateRegisterOrder) {
              // MOVS/STOS keep EAX and EDX. ECX is an output, not its
              // old count. Only an independently established argument slot
              // can consume that output.
              const int Count = regToIntArgIdx(x86reg::RCX);
              if (!RegparmSetup.empty() && FoundMask[Count] &&
                  llvm::is_contained(Prev.IntrinsicOutputs, Found[Count])) {
                FoundMask[Count] = false;
                Found[Count] = MedVar();
                RegparmSetup[Count] = -1;
              }
              BeforeString = true;
              IsCall = false;
            }
          }
          // A preceding call's return value lands in the result register, which
          // is also argument register 0 on these ABIs, so it is the reaching
          // definition for a following call's argument when nothing overwrites
          // it in between — the accumulator chain `acc = f(acc, i)`.  Record it
          // (only if the slot is still open) before stopping the backward scan.
          if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size > 0 &&
              (!BeforeString || Prev.Output.RegOff == x86reg::RDX ||
               (Prev.Output.RegOff == x86reg::RAX &&
                (CalleeRegArgs > 0 || FoundMask[regToIntArgIdx(x86reg::RDX)] ||
                 FoundMask[regToIntArgIdx(x86reg::RCX)])))) {
            int ArgIdx = regToIntArgIdx(Prev.Output.RegOff);
            if (ArgIdx >= 0 && ArgIdx < MaxArgs && !FoundMask[ArgIdx]) {
              MedVar Source =
                  argRegSourceValueInBlock(Blk, J, TRI, IntegerLayout);
              if (LocalRegparm && Source.isConst() &&
                  Source.Provenance == ConstantAddressProvenance::Unknown &&
                  Prev.Opcode == NdOp::COPY && Prev.Inputs[0] == Source)
                bindI386LinuxAddressArgument(*Img, Func.Entry, Prev, Source);
              // A copy of a register's entry value into it sets nothing.
              const bool KeepsEntryValue = Source.Kind == MedVar::Reg &&
                                           Source.SSAVer == 0 &&
                                           Source.RegOff == Prev.Output.RegOff;
              // A synthetic low view of a restored entry word is not
              // the setup. Keep scanning for the explicit restore; a
              // view of an untouched live-in alone proves nothing.
              if (!RegparmSetup.empty() && KeepsEntryValue &&
                  Prev.Opcode == NdOp::SUBBYTES &&
                  Source.Size > Prev.Output.Size)
                continue;
              if (!RegparmSetup.empty() && !IsCall &&
                  (!KeepsEntryValue ||
                   (Prev.Opcode == NdOp::COPY && Prev.Addr != Func.Entry &&
                    Prev.Output != Source)))
                RegparmSetup[ArgIdx] = J;
              if (!(GoAssemblyFuncValueCall && KeepsEntryValue) &&
                  !(BeforeString && KeepsEntryValue && CalleeRegArgs < 0 &&
                    Prev.Output == Source)) {
                Found[ArgIdx] = Source;
                FoundMask[ArgIdx] = true;
                if (KeepsEntryValue && Prev.Output == Source &&
                    Prev.Addr == Func.Entry && &Blk == &Func.Blocks.front() &&
                    Prev.NumInputs == 1 &&
                    Prev.Inputs[0].Size == Prev.Output.Size &&
                    med_calling_conv_detail::isEntryLiveInCopy(
                        Prev, IntParamRegs[ArgIdx]) &&
                    Prev.Inputs[0].RegOff == Prev.Output.RegOff)
                  EntryCopies.set(ArgIdx);
              }
            }
          }
          if (IsCall)
            break;
        }
      // Go passes a func value its closure in a context register (RDX, arm64
      // R26): an indirect call whose target is the word at the address that
      // register holds (`mov rax, [rdx]; call rax`, or assembly's `mov rdx,
      // rdi; mov rdi, [rdi]; call rdi`) calls a closure, and the register is
      // its context, no argument.  Where the convention numbers it (Go
      // assembly and stack-ABI code read as System V's), setting it passes
      // no RDI or RSI before it.
      if (CI.IsIndirect && Img && Op.NumInputs >= 1 &&
          isGoCode(*Img, Func.Entry))
        if (const auto Context = goClosureContextRegister(TheArch)) {
          const int Slot = regToIntArgIdx(*Context);
          if (Slot >= 0 && Slot < MaxArgs && FoundMask[Slot] &&
              callsThroughContext(Blk, static_cast<int>(OI), Op.Inputs[0],
                                  Found[Slot])) {
            FoundMask[Slot] = false;
            Found[Slot] = MedVar();
          }
        }
      const std::vector<bool> SetInBlock = FoundMask;
      // The nearest in-block register write executes after the block PHIs and
      // reaches this call even when its source is a constant.  Only slots with
      // no such write may fall back to an entry PHI below.

      // A BLR target is not an ABI argument.  When the function pointer came
      // from an incoming integer parameter (commonly x0 in a mixed
      // `double, fnptr` signature), the ordinary backward register scan sees
      // that still-live parameter and incorrectly appends it as callee arg0.
      // Remember the target's proven incoming-register provenance and remove
      // only a recovered slot carrying that exact same provenance after the
      // cross-block register scans below.  If clang moved a real argument into
      // x0 before BLR, its provenance differs and it is retained.
      std::optional<int> IndirectTargetArgIdx;
      if (CI.IsIndirect && Op.NumInputs >= 1)
        IndirectTargetArgIdx = resolveIndirectTargetArgIdx(
            Blk, static_cast<int>(OI), TRI, Op.Inputs[0], IntegerLayout);

      // The stack-store scan is windowed to the outgoing-arg setup just before
      // the call; it stops at the previous call boundary and lets the closest
      // store to each slot win.
      int StoreScanStart = 0;

      // A tail jump, which CFG building rewrites as a CALL and a RETURN of
      // the same instruction, enters the callee on this function's own stack:
      // its stack arguments sit where the callee's entry finds them, above
      // the incoming return address on x86 and M68K. Modeling a wide
      // return may insert register extracts between the call and return.
      const bool IsTailJump =
          Op.IsTailCall ||
          (OI + 1 < Blk.Ops.size() && Blk.Ops[OI + 1].Opcode == NdOp::RETURN &&
           Blk.Ops[OI + 1].Addr == Op.Addr);
      IntegerArgumentLayout CallLayout = IntegerLayout;
      if (IsTailJump)
        CallLayout.CallStackBase = IntegerLayout.EntryStackBase;

      // The SP offset at the call site, so pushed arguments can be placed at
      // their true distance from it regardless of the moving stack pointer left
      // by successive `push`es (x86/x64 pass stack arguments by `push`,
      // AArch64/ ARM by `str [sp,#k]`).  The call-site SP is the most recent
      // stack-pointer definition before the call (entry SP = offset 0).
      bool HaveCallSpDelta = false;
      bool HaveCallSpBasis = false;
      int64_t CallSpDelta = 0;
      std::map<SpOffsetKey, int64_t> CallSpOffsets;
      for (int J = static_cast<int>(OI) - 1; J >= 0; --J) {
        auto &Prev = Blk.Ops[J];
        if (Prev.Output.Kind == MedVar::Reg &&
            Prev.Output.RegOff == TRI.StackPointer) {
          auto D = StackDeltas.query(Prev.Output);
          // A split argument setup can contain a spill based on the entry
          // frame. Relative pushes alone cannot disprove that alias. Resolve
          // the loop-carried SP equations together, including the final push.
          // Only a fixed regparm tail has a known end. A variadic call
          // could otherwise consume a local adjacent to its final push.
          if (!D && KernelRegparm && !CI.IsIndirect && Blk.Preds.size() > 1 &&
              !HeaderVariadic && !OpenVariadicArity && CalleeRegArgs > 0 &&
              CalleeArgs > CalleeRegArgs)
            D = StackDeltas.queryCyclicSP(Prev.Output);
          if (D) {
            CallSpDelta = *D;
            HaveCallSpDelta = true;
          }
          // Relative-offset fallback: map the call SP's own definition chain so
          // pushes can still be placed when the absolute entry delta is
          // unavailable (a post-loop push chain threading a loop-carried PHI).
          buildCallSpOffsets(Func, TRI, Prev.Output, 0, CallSpOffsets, 0,
                             &DefSites);
          HaveCallSpBasis = true;
          break;
        }
      }
      if (!HaveCallSpBasis || !HaveCallSpDelta) {
        ReachingStackPtrResult Reaching = findReachingStackPtr(
            Func, TRI, Blk.Id, static_cast<int>(OI), StackDeltas, &BlockIds);
        if (!HaveCallSpBasis && Reaching.Basis) {
          buildCallSpOffsets(Func, TRI, *Reaching.Basis, 0, CallSpOffsets, 0,
                             &DefSites);
          HaveCallSpBasis = true;
        }
        if (!HaveCallSpDelta && Reaching.Delta) {
          CallSpDelta = *Reaching.Delta;
          HaveCallSpDelta = true;
        }
      }

      // A split cdecl argument on each predecessor must survive any
      // intervening spill. Map only the proved incoming EBP; the normal
      // stack-store scan still checks every overlapping byte and edge.
      if (KernelRegparm && Logger && HaveCallSpDelta && CallSpDelta < 0 &&
          Blk.Preds.size() > 1) {
        if (!CheckedColdFrame) {
          CheckedColdFrame = true;
          ColdFrame = x86LinuxColdFrame(*Img, Func);
        }
        if (ColdFrame)
          if (auto Offset = safety::detail::checkedStackOffset(
                  *ColdFrame, CallSpDelta, /*Subtract=*/true))
            for (const auto &P : Func.Params)
              if (!P.SSAVer && P.RegOff == TRI.FramePointer && P.Size == 4)
                CallSpOffsets.try_emplace(SpOffsetKey{P.Id, P.SSAVer, P.RegOff},
                                          *Offset);
      }

      // Preserve an established absolute relation, including negative offsets
      // and overflow. Only a missing absolute relation may use the call-SP map.
      // An open variadic tail has no end of its own: its position alone does
      // not give it the frame local stored beside the last push.
      const bool OpenKernelTail = KernelRegparm && !CI.IsIndirect &&
                                  (HeaderVariadic || OpenVariadicArity);
      // A store into the call's own target slot does not prove another
      // argument. Keep a separate push of the same value, and keep stores
      // through the frame pointer into a reserved argument area.
      std::optional<int64_t> TargetSlot;
      if (PushedWords && HaveCallSpDelta && CI.IsIndirect &&
          !IsIndirectImport && !Op.SourceCallHint && CalleeArgs < 0 &&
          !Op.IsTailCall && !IsTailJump)
        TargetSlot = PushedWords->frameTarget(Blk, OI, CallSpDelta);
      auto IsFrameLocal = [&](const MedVar &Address) {
        if (!OpenKernelTail &&
            (!TargetSlot || StackDeltas.query(Address) != TargetSlot))
          return false;
        return addressedBelowItsStackPointer(Func, TRI, Address, &DefSites);
      };
      auto CallRelativeStackOffset = [&](const MedVar &Address) {
        if (HaveCallSpDelta)
          if (auto Delta = StackDeltas.query(Address))
            return safety::detail::checkedStackOffset(*Delta, CallSpDelta,
                                                      /*Subtract=*/true);
        return relStackOff(Func, TRI, Address, CallSpOffsets, 0, &DefSites);
      };

      // A call-site split (including an EH boundary) does not clobber the
      // dedicated result register. Find one reaching setup and reuse it for
      // both the variadic decision and the final hidden argument. A join
      // needs its SSA PHI; choosing one predecessor would change the buffer.
      bool ResultReachesEntry = false;
      const auto [ResultPointer,
                  FrameResult] = [&]() -> std::pair<MedVar, bool> {
        const uint64_t IRR = TRI.indirectResultReg();
        if (!IRR || !BlockIds.unique())
          return {};
        const MedBlock *Setup = &Blk;
        size_t End = OI;
        std::set<int> Seen;
        while (Setup && Seen.insert(Setup->Id).second) {
          for (size_t J = End; J > 0; --J) {
            const auto &Prev = Setup->Ops[J - 1];
            if (endsCallArgumentSetup(Prev, /*RegistersOnly=*/true))
              return {};
            if (Prev.Output.Kind == MedVar::Reg && Prev.Output.RegOff == IRR &&
                Prev.Output.Size) {
              // A narrow SUBBYTES sync reads the full result pointer; it
              // does not overwrite its upper bytes with an unknown value.
              const MedVar Pointer = argRegSourceValueInBlock(
                  *Setup, static_cast<int>(J) - 1, TRI, IntegerLayout);
              if (Pointer.Size != TRI.PointerSize)
                return {};
              return {Pointer,
                      derivesFromFrameReg(*Setup, TRI, Pointer) ||
                          DefSites
                              .entryStackOffset(Pointer, TheArch,
                                                Img ? Img->abiFormat()
                                                    : BinaryFormat::Unknown,
                                                StackEntryKind::Call)
                              .has_value()};
            }
          }
          if (Setup->isRuntimeEntry())
            return {};
          for (const PhiNode &Phi : Setup->Phis)
            if (Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == IRR &&
                Phi.Output.Size == TRI.PointerSize)
              return {Phi.Output,
                      DefSites
                          .entryStackOffset(Phi.Output, TheArch,
                                            Img ? Img->abiFormat()
                                                : BinaryFormat::Unknown,
                                            StackEntryKind::Call)
                          .has_value()};
          if (Setup->Preds.empty() && Setup->isFunctionEntry(Func.Entry)) {
            ResultReachesEntry = true;
            return {};
          }
          if (Setup->Preds.size() != 1)
            return {};
          Setup = BlockIds.first(Setup->Preds.front());
          if (Setup) {
            End = Setup->Ops.size();
          }
        }
        return {};
      }();
      const bool IndirectSretSetup = CI.IsIndirect && FrameResult;

      AbiCallContext Ctx{Func,
                         Blk,
                         static_cast<int>(OI),
                         CI,
                         TRI,
                         TheArch,
                         Fmt,
                         CallLayout,
                         Found,
                         FoundMask,
                         FromStackScan,
                         MaxArgs,
                         CallRelativeStackOffset,
                         &BlockIds};
      Ctx.Definitions = &DefSites;
      if (OpenKernelTail || TargetSlot)
        Ctx.IsFrameLocal = IsFrameLocal;

      // A variadic routine of the image keeps its arity open for the
      // overflow its callers pass (callRecoveryTotalArity), which says
      // nothing of what a tail jump to it passes on untouched.  Its stack
      // arguments are the slots a call fills, but not one that holds only a
      // scratch register's undefined incoming value, as the alignment
      // `push rax` of `long f(void) { return logv("y") + 1; }` does
      // (holdsUndefinedIncomingScratch).
      const bool UndefinedScratchSlots =
          OpenVariadicArity && Convention &&
          Convention->UndefinedIncomingScratchRegisters;
      auto UndefinedScratchSlot = [&](const MedVar &Stored) {
        return UndefinedScratchSlots &&
               holdsUndefinedIncomingScratch(Func, TheArch, Fmt, Stored);
      };
      int FormatPrefix = 0;
      bool Printk = false;
      bool DeviceLog = false;
      bool EFIRuntime = false;
      std::optional<int> EFIWords;
      if (IntRegArgsApply && Img && Img->AArch64LinuxKernel && !CI.IsIndirect &&
          !PatchedCallee && !HeaderVariadic && !PrototypeArguments &&
          !Op.SourceCallHint) {
        const auto &ABIs = Img->AArch64LinuxKernel->RoutineABIs;
        if (const auto It = ABIs.find(CI.TargetAddr); It != ABIs.end()) {
          FormatPrefix = aarch64LinuxFormatPrefix(It->second);
          Printk = It->second == AArch64LinuxRoutineABI::Printk;
          DeviceLog = It->second == AArch64LinuxRoutineABI::DeviceLog;
          EFIRuntime = It->second == AArch64LinuxRoutineABI::EFIRuntimeWrapper;
          if (EFIRuntime) {
            if (FoundMask[1])
              EFIWords = efiRuntimeWords(*Img, Found[1], DefSites);
            else if (const auto *Phi =
                         argPhiReachingCall(Func, Blk, static_cast<int>(OI),
                                            TRI, 1, IntegerLayout, Fmt))
              EFIWords = efiRuntimeWords(*Img, Phi->Output, DefSites);
            if (EFIWords)
              CalleeRegArgs = CalleeArgs = *EFIWords;
          }
        }
      }
      // A local AArch64 callee can fit its full signature in registers.
      // A fixed x64 callee's entry summary can also prove it reads no
      // stack slots, including when only the caller was selected. A local
      // can occupy the first outgoing slot on SysV or above Win64 home
      // space. A logger's fixed prefix says nothing about its stack tail.
      bool NoStackParameters =
          !CI.IsIndirect && !IsRelocExtern && !IsDirectImport &&
          !UseExternalArity && !HeaderVariadic &&
          (!OpenVariadicArity || EFIWords) &&
          CalleeArgs <= static_cast<int>(IntParamRegs.size()) &&
          ((TheArch == Arch::AArch64 && CalleeRegArgs >= 0 &&
            CalleeArgs >= 0) ||
           ((Func.CC == CallingConv::Win64 ||
             (TheArch == Arch::X64 && Fmt == BinaryFormat::ELF && !Logger)) &&
            SummarizedIntegerOperands && Op.CalleeStackArgs == 0 &&
            !CI.ArgumentsInCalleeRegisterOrder));

      // An omitted logger (including a CFI tail slot) can appear to read
      // just its register prefix. A constant format at this call can
      // require more. Use that bound before looking for outgoing stores,
      // not a maximum across callers, and never infer it from writable text.
      std::optional<std::vector<TypeRef>> LogTypes;
      const auto ReadLogTypes = [&] {
        if (!FormatPrefix || !FoundMask[FormatPrefix - 1])
          return;
        const auto Formats = constantsHeld(Found[FormatPrefix - 1], DefSites);
        const auto &Kernel = *Img->AArch64LinuxKernel;
        if (Formats && Formats->size() == 1 &&
            *Formats->begin() >= Kernel.ReadOnlyData.first &&
            *Formats->begin() < Kernel.ReadOnlyData.second)
          if (const auto Text =
                  formatText(*Img, *Formats->begin(), false, false, nullptr))
            LogTypes = linuxPrintfArgumentTypes(*Text);
      };
      if (NoStackParameters && FormatPrefix && HaveCallSpDelta &&
          CallSpDelta < 0 && !Op.IsTailCall && !Func.SkippedSSA &&
          Func.CompleteLiftCoverage &&
          std::all_of(
              FoundMask.begin(), FoundMask.begin() + IntParamRegs.size(),
              [](bool Set) { return Set; })) {
        ReadLogTypes();
        if (LogTypes && FormatPrefix + LogTypes->size() > IntParamRegs.size() &&
            FormatPrefix + LogTypes->size() <= MaxArgs) {
          CalleeArgs = static_cast<int>(FormatPrefix + LogTypes->size());
          NoStackParameters = false;
        }
      }

      // A value spilled to the call frame before the call (an outgoing `push` /
      // `str [sp,#k]` landing at or above the call SP) means the ABI has run
      // out of parameter registers — so every parameter register is necessarily
      // a real argument.  Detect this up front so a loop-carried value parked
      // in a parameter register, recovered only via its block PHI, still fills
      // its slot even though it sits "below" an already-found stack argument.
      bool HasStackArg = false;
      bool HasStackArgAtCallSP = false;
      int FirstStackStore = -1;
      std::set<int64_t> StoredHere;
      for (int J = static_cast<int>(OI) - 1;
           !NoStackParameters && J >= StoreScanStart; --J) {
        auto &Prev = Blk.Ops[J];
        if (endsCallStackSetup(Prev))
          break;
        if (Prev.Opcode == NdOp::STORE && Prev.NumInputs >= 2 &&
            Prev.MemoryAddressSpace == NdMemoryAddressSpace::Default)
          if (auto Rel = CallRelativeStackOffset(Prev.Inputs[0]);
              Rel && *Rel >= 0) {
            if (*Rel < CallLayout.CallStackBase ||
                IsFrameLocal(Prev.Inputs[0]) ||
                UndefinedScratchSlot(Prev.Inputs[1]))
              continue;
            HasStackArg = true;
            StoredHere.insert(*Rel);
            const int64_t FirstStackOff = CallLayout.CallStackBase;
            if (*Rel == FirstStackOff &&
                !(Prev.Inputs[1].Kind == MedVar::Reg &&
                  TRI.isFrameOrLinkReg(Prev.Inputs[1].RegOff))) {
              if (!HasStackArgAtCallSP)
                FirstStackStore = J;
              HasStackArgAtCallSP = true;
            }
          }
      }
      // A branch or EH boundary may split the setup from the call on any
      // architecture. A fixed stack slot can also take different values
      // from the incoming edges of a join.
      CallSetupStackJoins StackJoins;
      const bool NeedsStackBoundary =
          Convention && Convention->PairAlignedWideArguments &&
          !CI.IsIndirect && !HeaderVariadic && !OpenVariadicArity &&
          CalleeArgs > int(IntParamRegs.size());
      const bool Win64Stack = TheArch == Arch::X64 && Fmt == BinaryFormat::COFF;
      // The register prefix of an i386 regparm call can end before ECX:
      // a wide argument which no longer fits starts on the stack.
      // A cdecl variadic call can merge distinct format pointers. Only
      // materialize complete, proven carrier words for its fixed prefix.
      const bool KernelStackPrefix = KernelRegparm && !CI.IsIndirect &&
                                     !IsRelocExtern && !IsDirectImport &&
                                     CalleeRegArgs == 0 && CalleeArgs > 0 &&
                                     Img->isCodeAddress(CI.TargetAddr);
      const bool RegparmStack = (LocalRegparm || KernelStackPrefix) &&
                                CalleeRegArgs >= 0 &&
                                CalleeRegArgs <= int(IntParamRegs.size()) &&
                                CalleeArgs > CalleeRegArgs;
      const int StackPrefix =
          RegparmStack ? CalleeRegArgs : int(IntParamRegs.size());
      // A linked amd64 kernel can share the call after pushing different
      // seventh arguments. Require a fixed stack tail, not a logger's
      // register save area or a caller spill at the top of the stack.
      const bool KernelStackTail =
          TheArch == Arch::X64 && Fmt == BinaryFormat::ELF &&
          CalleeArgs > StackPrefix && !CI.IsIndirect && !IsRelocExtern &&
          !IsDirectImport && !PatchedCallee && !Logger && !GoArgumentLayout &&
          Img && isLinuxKernelTypeImage(*Img) &&
          Img->isCodeAddress(CI.TargetAddr);
      // AAPCS64: an internal callee's fixed stack suffix can be set
      // on different arms of a diamond. Require an actual outgoing frame.
      const bool KernelAAPCS64 =
          TheArch == Arch::AArch64 && CalleeArgs > StackPrefix &&
          CalleeRegArgs >= 0 && !CI.IsIndirect && !IsRelocExtern &&
          !IsDirectImport && !PatchedCallee && !GoArgumentLayout &&
          !UseExternalArity && !PrototypeArguments && !ImportStackArgs &&
          !Func.SkippedSSA && Func.CompleteLiftCoverage && HaveCallSpDelta &&
          CallSpDelta < 0 && CallSpDelta >= -limits::kMaxFrameSize &&
          CalleeArgs <= MaxArgs &&
          CallLayout.CallStackBase +
                  int64_t(CalleeArgs - StackPrefix) * CallLayout.SlotBytes <=
              -CallSpDelta &&
          Img && Img->AArch64LinuxKernel && Img->isCodeAddress(CI.TargetAddr);
      const bool JoinCallSetup =
          !CI.IsIndirect && !Op.SourceCallHint &&
          (!Op.IsTailCall || (TheArch == Arch::ARM && IsTailJump)) &&
          Op.CalleeVectorArgs <= 0 && !Op.CalleeVectorSlots &&
          CalleeArgs > StackPrefix;
      const bool RecoverStackJoins =
          (RegparmStack || ((Win64Stack || KernelStackTail || KernelAAPCS64 ||
                             (TheArch == Arch::ARM && NeedsStackBoundary)) &&
                            !CI.ArgumentsInCalleeRegisterOrder)) &&
          (KernelStackPrefix || (!HeaderVariadic && !OpenVariadicArity)) &&
          JoinCallSetup;
      // For a variadic routine in this image the arity bounds the search.
      // It does not require any one caller to fill a particular stack slot.
      const bool JoinVariadicWords =
          JoinCallSetup && Win64Stack && OpenVariadicArity && !HeaderVariadic &&
          !CI.ArgumentsInCalleeRegisterOrder && !UseVariableArity &&
          !IsRelocExtern && !IsDirectImport && !PatchedCallee && !Logger &&
          !GoArgumentLayout && HaveCallSpDelta && Img &&
          Img->isCodeAddress(CI.TargetAddr);
      // Nothing says how many words a call through a pointer passes: in a
      // reserved area they are the ones every way to it stores, up to the
      // first that some way does not or that this function uses itself.  Its
      // own locals lie behind the last argument.
      const bool OpenStackWords =
          Convention && Convention->ReservedOutgoingArea && CI.IsIndirect &&
          !CI.ArgumentsInCalleeRegisterOrder && !Op.SourceCallHint &&
          !Op.IsTailCall && !HeaderVariadic && !OpenVariadicArity &&
          (CalleeArgs < 0 || (UseVariableArity && MayCallAnother));
      bool StackSetupIncomplete = false;
      std::map<int64_t, CallSetupStackLane> WideStackSlots;
      std::optional<AbiCallContext> StackContext;
      if (NeedsStackBoundary) {
        StackContext.emplace(Ctx);
        StackContext->MaxArgs =
            std::min(CalleeArgs, MaxArgs) - int(IntParamRegs.size());
      }
      bool ReusedStreamSlot = false;
      const auto &StackProof = StackContext ? *StackContext : Ctx;
      const int ProbedStackSlots = StackProof.MaxArgs;
      auto ReachingStackStores = callSetupStackStores(
          StackProof,
          RecoverStackJoins || OpenStackWords || JoinVariadicWords ? &StackJoins
                                                                   : nullptr,
          nullptr, NeedsStackBoundary ? &StackSetupIncomplete : nullptr,
          NeedsStackBoundary ? &WideStackSlots : nullptr,
          TheArch == Arch::X86 && Fmt == BinaryFormat::COFF &&
                  HaveCallSpDelta && CallSpDelta < 0 && !CI.IsIndirect &&
                  CalleeArgs > 0
              ? Img
              : nullptr,
          &ReusedStreamSlot, JoinVariadicWords);
      // The two pushes share the outer call's SP. The local slot scan
      // can miss the deeper word across the nested call. Reserve it only
      // with an absolute entry-SP proof, never a relative argument index.
      if (ReusedStreamSlot && HaveCallSpDelta && CallSpDelta < 0 &&
          CallSpDelta >= -limits::kMaxFrameSize)
        Func.FrameSize = std::max(Func.FrameSize, -CallSpDelta);
      // A literal can prove anonymous cdecl slots before the scan drops
      // incoming registers as alignment saves or discards predecessor
      // joins. The declaration's fixed prefix does not change. Only use
      // a full, unchanged word reaching the call on every incoming path.
      std::optional<size_t> LoggerWords;
      std::optional<size_t> FormatJoin;
      MedOp *FormatChoice = nullptr;
      uint64_t LoggerPointers = UINT64_MAX;
      if (Logger && TheArch == Arch::X86 && StackOnlyCall) {
        const auto FormatSlot =
            CallLayout.CallStackBase + Logger->formatIndex() * 4;
        const auto Words = [&](const MedVar &V) -> std::optional<size_t> {
          if (V.Size == 4 && V.isConst())
            if (auto Named = formatIntegerArguments(
                    *Img, V.ConstVal, /*SingleWord=*/true,
                    /*PlainInitialText=*/false, RelocationSymbols, Logger,
                    &LoggerPointers))
              return Logger->FixedCount + *Named;
          return std::nullopt;
        };
        if (auto It = ReachingStackStores.find(FormatSlot);
            It != ReachingStackStores.end()) {
          const auto &V = It->second;
          if (V.isConst())
            LoggerWords = Words(V);
          else if (auto *Choice = selectedFormat(*Img, Func, Blk, Op, V,
                                                 BlockIds, StackDeltas)) {
            const auto &Left = Choice->Inputs[1];
            const auto &Right = Choice->Inputs[2];
            // Call recovery can run again after propagation. A previous
            // binding still proves the arity; do not count the private
            // spill as an extra argument on the second pass.
            if (Left.Provenance == Right.Provenance &&
                (Left.Provenance == ConstantAddressProvenance::Unknown ||
                 Left.Provenance == ConstantAddressProvenance::DataAddress)) {
              const auto Count = Words(Left);
              if (Count && Count == Words(Right)) {
                LoggerWords = Count;
                FormatChoice = Choice;
              }
            }
          }
        } else if (auto Join = StackJoins.Slots.find(FormatSlot);
                   Join != StackJoins.Slots.end()) {
          // A spill immediately above the pushed prefix is not an
          // anonymous argument. All leaves of this bounded store plan
          // must prove the same arity, not necessarily the same text.
          llvm::SmallVector<size_t, 4> Pending{Join->second};
          while (!Pending.empty()) {
            const auto &Node = StackJoins.Nodes[Pending.pop_back_val()];
            for (const auto &Arg : Node.Args) {
              if (const auto *Child = std::get_if<size_t>(&Arg.second)) {
                Pending.push_back(*Child);
                continue;
              }
              const auto Count = Words(std::get<MedVar>(Arg.second));
              if (!Count || (LoggerWords && Count != LoggerWords)) {
                LoggerWords.reset();
                Pending.clear();
                break;
              }
              LoggerWords = Count;
            }
          }
          if (LoggerWords)
            FormatJoin = Join->second;
        }
      }
      // The i386 format counts physical cdecl words, including both
      // halves of wide integers. Only a proven format may extend the
      // inferred window. The normal stack checks still have to supply
      // every word before the call can have exact operands.
      if (LoggerWords && *LoggerWords > limits::kMaxCallArgs &&
          *LoggerWords <= limits::kMaxBoundSourceCallArgs) {
        MaxArgs = static_cast<int>(*LoggerWords);
        Ctx.MaxArgs = MaxArgs;
        Found.resize(MaxArgs);
        FoundMask.resize(MaxArgs);
        FromStackScan.resize(MaxArgs);
      }
      int RequiredWords =
          LoggerWords ? static_cast<int>(*LoggerWords) : CalleeArgs;
      if (OpenStackWords) {
        const auto OffsetOf = [&](int Slot) {
          return CallLayout.CallStackBase +
                 int64_t(Slot - StackPrefix) * CallLayout.SlotBytes;
        };
        const auto IsOwn = [&](int Slot) {
          if (!HaveCallSpDelta)
            return false;
          return ownPlaces().anyIn(CallSpDelta + OffsetOf(Slot),
                                   CallLayout.SlotBytes);
        };
        int Words = StackPrefix;
        while (Words < MaxArgs &&
               (StoredHere.count(OffsetOf(Words)) ||
                ReachingStackStores.count(OffsetOf(Words)) ||
                StackJoins.Slots.count(OffsetOf(Words))) &&
               !IsOwn(Words))
          ++Words;
        RequiredWords = std::max(RequiredWords, Words);
        HasStackArg = RequiredWords > StackPrefix;
        std::erase_if(ReachingStackStores, [&](const auto &Item) {
          return Item.first >= OffsetOf(RequiredWords);
        });
      }
      // A W store fills an int slot, not a pointer. Only an unchanged
      // format at its fixed ABI position can prove the padding. Decode it
      // once, and only if the stack proof actually needs this evidence.
      if (KernelAAPCS64 && !LogTypes &&
          llvm::any_of(StackJoins.Slots, [&](const auto &Item) {
            return StackJoins.Nodes[Item.second].Bytes == sizeof(uint32_t);
          }))
        ReadLogTypes();
      if (JoinVariadicWords &&
          (!StackJoins.Slots.empty() || !StackJoins.Reloads.empty())) {
        // Check the whole word on each path, including any padding
        // of a shorter list. A scratch register can be an alignment save.
        const auto WholeWord = [&](const MedVar &Value) {
          return Value.Size == CallLayout.SlotBytes &&
                 Value.Kind != MedVar::Unspecified &&
                 !UndefinedScratchSlot(Value);
        };
        // The plan lists children before their users. Check each input
        // once, before allocating any PHIs.
        std::vector<bool> Complete;
        for (const auto &Node : StackJoins.Nodes)
          Complete.push_back(llvm::all_of(Node.Args, [&](const auto &Arg) {
            if (const auto *Value = std::get_if<MedVar>(&Arg.second))
              return WholeWord(*Value);
            return bool(Complete[std::get<size_t>(Arg.second)]);
          }));

        // Join only the consecutive prefix below the entry SP, up to a
        // gap or a local. Leave independent scalar recovery unchanged.
        int64_t Offset = CallLayout.CallStackBase;
        for (int Slot = StackPrefix; Slot < std::min(RequiredWords, MaxArgs);
             ++Slot, Offset += CallLayout.SlotBytes) {
          if (CallSpDelta > -Offset - CallLayout.SlotBytes ||
              ownPlaces().anyIn(CallSpDelta + Offset, CallLayout.SlotBytes))
            break;
          const auto Store = ReachingStackStores.find(Offset);
          if (Store != ReachingStackStores.end() && WholeWord(Store->second))
            continue;
          // Read the actual word after the last byte update on each path.
          // The address comes from a common initializer or a later patch.
          if (auto Read = StackJoins.Reloads.find(Offset);
              Read != StackJoins.Reloads.end()) {
            auto [Address, Inside] = Read->second;
            if (Inside) {
              MedOp Base;
              Base.Opcode = NdOp::INT_SUB;
              Base.Addr = Op.Addr;
              Base.OriginSeq = Op.OriginSeq;
              Base.Output.Kind = MedVar::Temp;
              Base.Output.Id = FreshId++;
              Base.Output.TheArch = TheArch;
              Base.Output.Size = CallLayout.SlotBytes;
              Base.addInput(Address);
              Base.addInput(
                  MedVar::makeConst(Inside, CallLayout.SlotBytes,
                                    ConstantAddressProvenance::Scalar));
              Address = Base.Output;
              CallLaneOps.push_back(std::move(Base));
            }
            MedOp Load;
            Load.Opcode = NdOp::LOAD;
            Load.Addr = Op.Addr;
            Load.OriginSeq = Op.OriginSeq;
            Load.Output.Kind = MedVar::Temp;
            Load.Output.Id = FreshId++;
            Load.Output.TheArch = TheArch;
            Load.Output.Size = CallLayout.SlotBytes;
            Load.addInput(Address);
            ReachingStackStores.emplace(Offset, Load.Output);
            CallLaneOps.push_back(std::move(Load));
            continue;
          }
          const auto Join = StackJoins.Slots.find(Offset);
          if (Join == StackJoins.Slots.end() || !Complete[Join->second])
            break;
        }
        StackJoins.Slots.erase(StackJoins.Slots.lower_bound(Offset),
                               StackJoins.Slots.end());
        StackJoins.Reloads.erase(StackJoins.Reloads.lower_bound(Offset),
                                 StackJoins.Reloads.end());
      }
      std::erase_if(StackJoins.Slots, [&](const auto &Item) {
        const int64_t Slot =
            StackPrefix +
            (Item.first - CallLayout.CallStackBase) / CallLayout.SlotBytes;
        if (Slot >= RequiredWords || Slot >= MaxArgs)
          return true;
        const auto Bytes = StackJoins.Nodes[Item.second].Bytes;
        if (Bytes == CallLayout.SlotBytes)
          return false;
        if (!KernelAAPCS64)
          return NeedsStackBoundary || RegparmStack || KernelStackTail;
        if (!LogTypes || Slot < FormatPrefix ||
            FormatPrefix + LogTypes->size() != size_t(RequiredWords))
          return true;
        const auto &Arg = (*LogTypes)[Slot - FormatPrefix];
        return Arg->Kind != NdTypeKind::Int || Arg->Size != Bytes;
      });
      if (!StackJoins.Slots.empty()) {
        HasStackArg = true;
        HasStackArgAtCallSP |=
            StackJoins.Slots.count(CallLayout.CallStackBase) != 0;
      }
      for (const auto &[Offset, Value] : ReachingStackStores) {
        if (NoStackParameters || UndefinedScratchSlot(Value))
          continue;
        HasStackArg = true;
        if (Offset == CallLayout.CallStackBase &&
            !(Value.Kind == MedVar::Reg && TRI.isFrameOrLinkReg(Value.RegOff)))
          HasStackArgAtCallSP = true;
      }
      const int NumIntParamRegs = static_cast<int>(IntParamRegs.size());

      // With positional slots a stack argument (`[rsp+20h]` on Win64) proves
      // every argument register is live at the call. An IAT INDIR_CALL is
      // otherwise treated as unknown-arity: the later pred stack scan records
      // only slot 4, and assemble skips the integer gaps, so Concatenate
      // becomes a single ESI clobber.
      // The positions number the convention's registers: a call in its
      // callee's own order has none, as Go's, which numbers its integer and
      // floating registers apart, and a local below its frame is no
      // argument that proves its registers live.
      const bool PositionalSlots = Convention &&
                                   Convention->PositionalArgumentSlots &&
                                   !CI.ArgumentsInCalleeRegisterOrder;
      if (PositionalSlots && HasStackArg && IntRegArgsApply) {
        for (int K = 0; K < NumIntParamRegs && K < MaxArgs; ++K) {
          if (FoundMask[K])
            continue;
          auto V =
              findReachingArgReg(Func, TRI, TheArch, Blk.Id, K, IntegerLayout,
                                 /*AllowUnknownLiveIn=*/false, nullptr, nullptr,
                                 static_cast<int>(OI), Fmt, &BlockIds);
          if (!V)
            continue;
          Found[K] = *V;
          FoundMask[K] = true;
        }
      }

      const auto PreparedOnEveryPath = [&](int K, const MedVar &V) {
        return !isEntryValueOf(Func, V, IntParamRegs[K], DefSites) &&
               setOnEveryWay(Func, V, callLeftovers(), DefSites) &&
               reachesOnEveryWay(Func, TRI, TheArch, V, Blk.Id,
                                 static_cast<int>(OI), K, IntegerLayout, Fmt,
                                 BlockIds);
      };

      // A MIPS PIC import can get its format from before a branch
      // and select the first unnamed argument on the two arms. Account
      // for the named registers before scanning consecutive PHIs.
      const int PrintRegisters = [&]() -> int {
        if (!IsIndirectImport || !isMIPS(TheArch) || Fmt != BinaryFormat::ELF ||
            PatchedCallee || PrototypeArguments || Op.SourceCallHint ||
            IntegerSummary || HeaderVariadic || UseExternalArity ||
            UseVariableArity || Func.SkippedSSA || !BlockIds.unique() ||
            Blk.Preds.size() < 2 || Blk.isRuntimeEntry() ||
            Func.ModuleAnalysisRoots.contains(Blk.StartAddr))
          return 0;
        const auto *Format = libc::libcPrintfFormat(CI.TargetName);
        if (!Format ||
            Format->ParamCount != libc::varArgFixedCount(CI.TargetName, LibC))
          return 0;
        return std::min<int>(Format->ParamCount, NumIntParamRegs);
      }();

      // An argument already resident in its parameter register — a loop-carried
      // value never re-moved before the call, e.g. `for(...) acc = f(acc, i)`
      // keeps `acc` in arg0 across iterations — leaves no in-block write for
      // the backward scan above to see.  Recover it from the block's PHI for
      // that argument register, where the PHI still holds the register at the
      // call: the backward scan stops at the nearest earlier call, which
      // changes a caller-saved argument register, and then the register holds
      // that call's leftover, which the cross-block search below finds.
      //
      // Indirect call: the arity is unknown, so fill consecutive slots from
      // arg0 until a slot has no reaching PHI.  Direct call: arguments are
      // consecutive, so a found argN proves arg0..argN are all real; without
      // that proof a trailing phi-derived slot could invent an argument the
      // callee never takes.  But a stack argument proves every parameter
      // register is real, so extend the search across the whole
      // parameter-register file in that case.
      int MaxRegArg = -1;
      for (int K = 0; K < MaxArgs; ++K)
        if (FoundMask[K])
          MaxRegArg = K;
      int RegPhiLimit = MaxRegArg;
      if (EFIWords)
        // The shared BL can start its block. Look for all the service
        // operands in the incoming PHIs even without a local definition.
        RegPhiLimit = *EFIWords - 1;
      if (HasStackArg)
        RegPhiLimit = std::max(RegPhiLimit, NumIntParamRegs - 1);
      // Join that PHIs the next integer arg (Win64 `mov r9d` in both
      // predecessors, `mov r8d` only at the call) is a real extra
      // argument.  Do not treat that like unused function-entry r9.
      if (!CI.IsIndirect && MaxRegArg >= 0 && !HasStackArg) {
        while (RegPhiLimit + 1 < NumIntParamRegs && RegPhiLimit + 1 < MaxArgs &&
               argPhiReachingCall(Func, Blk, static_cast<int>(OI), TRI,
                                  RegPhiLimit + 1, IntegerLayout, Fmt))
          ++RegPhiLimit;
      }
      for (int K = 0; IntRegArgsApply && K < MaxArgs; ++K) {
        if (FoundMask[K])
          continue;
        if (!CI.IsIndirect && K > RegPhiLimit)
          break; // direct call: never invent a trailing argument
        const PhiNode *Best = argPhiReachingCall(
            Func, Blk, static_cast<int>(OI), TRI, K, IntegerLayout, Fmt);
        if (!Best && K < PrintRegisters) {
          const auto V =
              findReachingArgReg(Func, TRI, TheArch, Blk.Id, K, IntegerLayout,
                                 /*AllowUnknownLiveIn=*/false, nullptr, nullptr,
                                 static_cast<int>(OI), Fmt, &BlockIds);
          if (!V || V->Size != IntegerLayout.SlotBytes ||
              !PreparedOnEveryPath(K, *V))
            break;
          Found[K] = *V;
          FoundMask[K] = true;
          continue;
        }
        if (!Best) {
          if (CI.IsIndirect)
            break;  // indirect arguments are consecutive from arg0
          continue; // direct: leave the gap for the stack scan to try
        }
        // A compiler sets each argument of a call on every way to it: a join
        // that brings what an earlier call left on one way passes nothing to
        // a callee whose arguments only the setup shows.
        if (CI.IsIndirect && llvm::any_of(Best->Args, [&](const auto &Arg) {
              return callLeftovers().contains(Arg.second);
            }))
          break;
        // A newly exposed PHI must provide one whole register per
        // incoming edge. A repeated edge cannot stand in for a missing one.
        if (PrintRegisters) {
          if (Best->ExceptionalEntry ||
              Best->Output.Size != IntegerLayout.SlotBytes ||
              Best->Args.size() != Blk.Preds.size())
            break;
          std::set<int> PendingEdges(Blk.Preds.begin(), Blk.Preds.end());
          if (llvm::any_of(Best->Args, [&](const auto &Arm) {
                return Arm.second.Size != IntegerLayout.SlotBytes ||
                       !PendingEdges.erase(Arm.first);
              }))
            break;
        }
        // An entry value where no parameter arrives is not an argument.
        if ((GoRegisterCall || PrintRegisters) &&
            !setOnEveryWay(Func, Best->Output, callLeftovers(), DefSites))
          break;
        Found[K] = Best->Output;
        FoundMask[K] = true;
      }

      // A summary that lists floating arguments beside the integer ones is
      // no claim of the whole list (IntegerSummary), yet it bound each
      // integer operand as an input of the call, which SSA renamed to the
      // value that reaches it (LowToMed).  Register DCE keeps the setup of
      // the platform's argument registers alone, so a register that is none
      // of them shows the scans above no write: Go's RAX and RBX in
      // `lea rax, [rsp+0x38]; xor ebx, ebx; ...; call strconv.genericFtoa`,
      // whose buffer and length printed unknown.  Such a slot carries the
      // bound operand.
      if (!SummarizedIntegerOperands && !HeaderVariadic && Convention &&
          Convention->RegisterArgumentsFromCalleeSummary &&
          Op.CalleeRegisterArgs > 0 && Op.CalleeVectorSlots == 0 &&
          Op.CalleeVectorArgs > 0 &&
          Op.CalleeRegisterArgs <= static_cast<int>(IntParamRegs.size()) &&
          Op.NumInputs >= 1u + Op.CalleeRegisterArgs)
        for (int K = 0; K < Op.CalleeRegisterArgs && K < MaxArgs; ++K)
          if (!FoundMask[K]) {
            Found[K] = Op.Inputs[K + 1];
            FoundMask[K] = true;
          }

      // A register argument can be materialised in a block that dominates the
      // call rather than the call's own block (e.g. a loop-invariant count set
      // before a vectorised loop whose predicated branches push the call into a
      // later block) — invisible to the in-block and in-block-PHI scans above.
      // For a direct call (arguments consecutive from arg0; the emitter
      // truncates any surplus to the callee arity) fill the remaining
      // consecutive register slots from the value reaching the call across the
      // CFG.
      // The incoming registers earlier calls made parameters: one this call
      // promotes for an argument it then drops is no parameter.
      std::set<uint64_t> PromotedBefore;
      for (const auto &Promoted : PromoteParams)
        PromotedBefore.insert(Promoted.first);
      bool Arg0FromInBlock = FoundMask[0];
      if (IntRegArgsApply) {
        const MedBlock *Checked = nullptr;
        if (CI.IsIndirect && Img && Img->AArch64LinuxKernel &&
            BlockIds.unique() && Op.NumInputs == 1)
          Checked = aarch64LinuxCFISetup(
              Blk, Op.Addr, [&](int Id) { return BlockIds.first(Id); },
              [&](const MedOp &Trap) {
                return aarch64LinuxCFIBreak(Trap) &&
                       Trap.Inputs[2] == Op.Inputs[0];
              });
        const auto *Common = Checked && Func.CompleteLiftCoverage &&
                                     !Func.SkippedSSA &&
                                     Func.UnsafeIndirectBranchAddresses.empty()
                                 ? commonLinuxCFISetup(*Checked, BlockIds)
                                 : nullptr;
        const auto CollectSetup = [&](const MedBlock &Setup,
                                      bool ForwardCallResult) {
          for (int J = static_cast<int>(Setup.Ops.size()) - 1; J >= 0; --J) {
            const auto &Prev = Setup.Ops[J];
            const bool Barrier =
                endsCallArgumentSetup(Prev, /*RegistersOnly=*/true);
            if (Barrier && !ForwardCallResult)
              return false;
            if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size) {
              const int K = regToIntArgIdx(Prev.Output.RegOff);
              if (K >= 0 && K < MaxArgs && !FoundMask[K]) {
                if (!ForwardCallResult &&
                    med_calling_conv_detail::isEntryLiveInCopy(
                        Prev, Prev.Output.RegOff) &&
                    ((&Setup != Checked && &Setup != Common) ||
                     !restoredLinuxArgument(*Img, Prev, K, Setup, *Checked,
                                            Op.Inputs[0], DefSites)))
                  continue;
                Found[K] =
                    argRegSourceValueInBlock(Setup, J, TRI, IntegerLayout);
                FoundMask[K] = true;
              }
            }
            if (Barrier)
              return false;
          }
          return true;
        };
        // The authenticated tail proof also preserves a prior call result
        // forwarded to the authenticated target (return fp(target(x))).
        if (const auto *Setup = authenticatedTailSetup(Blk, Op, BlockIds))
          CollectSetup(*Setup, true);
        // A dispatch branch or an EH range boundary can split ordinary
        // argument setup from an indirect call as well as result-buffer
        // setup. A unique normal predecessor keeps that setup intact. Stop
        // at calls, unknown effects, exceptional roots, joins and cycles;
        // none of those supplies a single continuing register definition.
        if (CI.IsIndirect && BlockIds.unique() &&
            llvm::none_of(
                llvm::ArrayRef(Blk.Ops).take_front(OI), [](const MedOp &Prev) {
                  return endsCallArgumentSetup(Prev, /*RegistersOnly=*/true);
                })) {
          const MedBlock *Setup = &Blk;
          std::set<int> Seen{Blk.Id};
          // Skip the resumable BRK and, when proved, a conditional update
          // to a non-argument scratch register before the check.
          while (Setup->ExceptionalPreds.empty()) {
            if (Setup == &Blk && Checked)
              Setup = Checked;
            else if (Setup == Checked && Common)
              Setup = Common;
            else if (Setup->Preds.size() == 1)
              Setup = BlockIds.first(Setup->Preds.front());
            else
              break;
            if (!Setup || !Seen.insert(Setup->Id).second ||
                !CollectSetup(*Setup, false))
              break;
          }
        }
      }
      // An unresolved pointer still has a consecutive setup prefix. A later
      // argument establishes the untouched incoming slots before it, just as
      // for a direct forwarder. The target register alone establishes none.
      const bool UnboundIndirect = CI.IsIndirect && !UseExternalArity &&
                                   !UseVariableArity && !HeaderVariadic;
      const bool UntypedWin64Callback =
          Win64Stack && PositionalSlots && UnboundIndirect && !GoRegisterCall &&
          !Func.SkippedSSA && Op.NumInputs == 1 && !Op.SourceCallHint &&
          !Op.IntegerCallSignature && !Op.ScalarCallSignature &&
          !PrototypeArguments && Op.CalleeRegisterArgs < 0 &&
          Op.CalleeVectorArgs < 0;
      // So has a call through a variable that may start another routine than
      // the one it was given first, where no summary bound what it sets.
      const bool SetsMoreThanFirst =
          UseVariableArity && MayCallAnother && Op.CalleeRegisterArgs < 0;
      const bool OpenPrefix = UnboundIndirect || SetsMoreThanFirst;
      // Only infer a callback argument from a register set up on each
      // incoming path. A PHI can mix an explicit write with a call clobber.
      const auto PartialCallbackRegister = [&](const MedVar &V, uint64_t Reg) {
        return UnboundIndirect && !IntegerSummary && !Op.SourceCallHint &&
               V.Kind == MedVar::Reg && DefSites.find(V).Phi &&
               leftGarbageOnSomeWay(V, Reg);
      };
      std::optional<MedVar> TargetSetupValue;
      int TargetSetupSlot = -1;
      if (OpenPrefix && Op.NumInputs && Op.Inputs[0].Kind == MedVar::Reg) {
        TargetSetupSlot = IntegerLayout.registerIndex(Op.Inputs[0].RegOff);
        if (TargetSetupSlot >= 0)
          if (const auto Site = DefSites.find(Op.Inputs[0]);
              !Site.Ambiguous && Site.Op)
            TargetSetupValue = argRegSourceValueInBlock(
                *Site.Block, int(Site.Op - Site.Block->Ops.data()), TRI,
                IntegerLayout);
      }
      // Nor does the register the target is loaded through
      // (`mov rdx, [config]; jmp [rdx+0x28]`): the call needs the address
      // there whatever it passes.
      std::optional<MedVar> TargetLoadBase;
      if (OpenPrefix && Op.NumInputs && !Op.Inputs[0].isConst())
        if (const auto Site = DefSites.find(Op.Inputs[0]);
            !Site.Ambiguous && Site.Op && Site.Op->Opcode == NdOp::LOAD &&
            Site.Op->NumInputs >= 1) {
          MedVar Address = Site.Op->Inputs[0];
          if (const auto Sum = DefSites.find(Address);
              !Sum.Ambiguous && Sum.Op && Sum.Op->Opcode == NdOp::INT_ADD &&
              Sum.Op->NumInputs >= 2 && Sum.Op->Inputs[1].isConst())
            Address = Sum.Op->Inputs[0];
          if (!Address.isConst())
            TargetLoadBase = Address;
        }
      const auto ServesTarget = [&](int K, const MedVar &Value) {
        return (IndirectTargetArgIdx && K == *IndirectTargetArgIdx) ||
               (K == TargetSetupSlot && TargetSetupValue &&
                Value == *TargetSetupValue) ||
               (Op.NumInputs && !Op.Inputs[0].isConst() &&
                Value == Op.Inputs[0]) ||
               (TargetLoadBase && Value == *TargetLoadBase);
      };
      const bool UseIndirectSetup =
          (Op.IndirectArgumentUpdates || Op.IndirectArgumentGap) &&
          UnboundIndirect && Op.NumInputs == 1 && !Op.Inputs[0].isConst() &&
          !Func.SkippedSSA && !IntegerSummary && !Op.SourceCallHint &&
          !Op.IntegerCallSignature && !Op.ScalarCallSignature &&
          !CI.ArgumentsInCalleeRegisterOrder && !OpenVariadicArity &&
          !GoRegisterCall && Convention &&
          Convention->IndirectCallsTakePrecedingSetup && BlockIds.unique() &&
          Blk.ExceptionalPreds.empty();
      // A System V callback may take a length accumulated by a loop
      // immediately before it. Only extend its setup for an update in
      // the register itself. A join of two reloads can instead supply
      // a different exit.
      const MedBlock *UpdateJoin = nullptr;
      if (UseIndirectSetup && Op.IndirectArgumentUpdates) {
        const auto *Join =
            Blk.Preds.size() == 1 ? BlockIds.first(Blk.Preds.front()) : &Blk;
        if (Join && Join->Preds.size() > 1 && Join->ExceptionalPreds.empty())
          UpdateJoin = Join;
      }
      // The call's block need not write an argument's register: where the ways
      // to the call set it before they meet, a join brings it there.  The last
      // register each of them sets is an argument, and so are those below it.
      if ((OpenStackWords || UpdateJoin) && IntRegArgsApply)
        for (int K = std::min(NumIntParamRegs, MaxArgs);
             K-- > 0 && !FoundMask[K];) {
          std::optional<MedVar> V;
          if (OpenStackWords)
            V = findReachingArgReg(Func, TRI, TheArch, Blk.Id, K, IntegerLayout,
                                   /*AllowUnknownLiveIn=*/false, nullptr,
                                   nullptr, static_cast<int>(OI), Fmt,
                                   &BlockIds);
          else if ((Op.IndirectArgumentUpdates >> K) & 1) {
            if (const auto *Phi = selectAuthoritativeArgPhi(
                    Func, *UpdateJoin, TRI, K, IntegerLayout))
              V = Phi->Output;
          }
          if (!V || ServesTarget(K, *V) || !PreparedOnEveryPath(K, *V))
            continue;
          Found[K] = *V;
          FoundMask[K] = true;
          break;
        }
      int IndirectPrefix = -1;
      if (OpenPrefix)
        for (int K = 0; K < NumIntParamRegs && K < MaxArgs; ++K)
          if (FoundMask[K] && !ServesTarget(K, Found[K]))
            IndirectPrefix = K;
      // Only the contiguous outgoing run, after excluding the caller's own
      // frame places, can establish the whole shared register prefix.
      const bool Win64StackPrefix =
          UntypedWin64Callback && OpenStackWords &&
          RequiredWords > StackPrefix && HaveCallSpDelta && !IsTailJump &&
          CallSpDelta <= -CallLayout.CallStackBase - CallLayout.SlotBytes &&
          !Op.ExactArguments && !Op.Inputs[0].isConst() &&
          !Func.ExactRegisterParameters;
      // Lowering may already have removed a load of a frame local. Only
      // promote a word the caller-side summary also established.
      const auto StackForwards = [&](int K) {
        return Win64StackPrefix && K < NumIntParamRegs &&
               K < std::numeric_limits<
                       decltype(Func.Win64EntryWordReads)>::digits &&
               (Func.Win64EntryWordReads & (1u << K));
      };
      // A Win64 scalar can follow an untouched incoming integer register.
      // Search for those earlier positions using the usual live-in checks.
      // The scalar itself must still reach this call below.
      int LastScalarSlot = -1;
      if (UntypedWin64Callback && Op.IndirectVectorSetup && !Op.IsTailCall &&
          !IsTailJump && !Op.ExactArguments && !Op.Inputs[0].isConst() &&
          !Func.ExactRegisterParameters) {
        const int Slots = std::min(
            {NumIntParamRegs, MaxArgs, static_cast<int>(FPParamRegs.size())});
        for (int K = Slots - 1; K > 0; --K) {
          const auto Bytes = Op.indirectVectorBytes(K);
          if (Bytes == sizeof(float) || Bytes == sizeof(double)) {
            LastScalarSlot = K;
            IndirectPrefix = std::max(IndirectPrefix, K - 1);
            break;
          }
        }
      }
      if (SetsMoreThanFirst)
        PassesAtLeast(IndirectPrefix + 1);
      // A forwarder sets none of them: its callers did.
      if (UnboundIndirect)
        IndirectPrefix = std::max(IndirectPrefix, HandedOnRegisters - 1);
      const bool OpenStubRegisters =
          IsDirectImport && UseVariableArity && OpenVariadicArity &&
          Convention && Convention->VariadicImportArgumentsInRegisters &&
          !PatchedCallee && !PrototypeArguments && !Op.SourceCallHint &&
          !HeaderVariadic;
      int ReadPrefix = 0;
      const CalleeEntryRegisters *EntryInputs = nullptr;
      if (EntryRegisterReads && CalleeRegArgs < 0 && !CI.IsIndirect &&
          !IsDirectImport && !IsRelocExtern && !HeaderVariadic &&
          !ExternalArity && !Op.SourceCallHint && !Op.IntegerCallSignature &&
          !Op.ScalarCallSignature)
        if (auto It = EntryRegisterReads->find(CI.TargetAddr);
            It != EntryRegisterReads->end()) {
          ReadPrefix = It->second.ReadPrefix;
          EntryInputs = &It->second;
        }
      if (IntRegArgsApply)
        for (int K = 0; K < NumIntParamRegs && K < MaxArgs; ++K) {
          if (UnboundIndirect && K > IndirectPrefix && !StackForwards(K))
            break;
          // A PLT stub borrows the named prefix of a variadic definition.
          // Extend only the total, and only for consecutive arguments set
          // in this block or on every way into a join at the call.
          if ((UseExternalArity || UseVariableArity) && K >= CalleeRegArgs) {
            if (!OpenStubRegisters || (K > 0 && !FoundMask[K - 1]))
              break;
            MedVar Value = Found[K];
            if (!SetInBlock[K]) {
              const auto *Phi = argPhiReachingCall(
                  Func, Blk, static_cast<int>(OI), TRI, K, IntegerLayout, Fmt);
              if (!Phi)
                break;
              Value = Phi->Output;
            }
            if (isEntryValueOf(Func, Value, IntParamRegs[K], DefSites) ||
                (!Value.isConst() &&
                 !setOnEveryWay(Func, Value, callLeftovers(), DefSites)))
              break;
            Found[K] = Value;
            FoundMask[K] = true;
            CalleeArgs = std::max(CalleeArgs, K + 1);
            continue;
          }
          if (FoundMask[K])
            continue;
          if (K > 0 && !FoundMask[K - 1])
            break; // keep arguments consecutive from arg0
          // Recover a pure live-in (a forwarded incoming register with no
          // reaching definition) only for a proven slot: the callee's known
          // arity, or a hole below a found argN (`lea rdx` without `mov rcx`
          // still has live-in rcx as arg0 on Win64). Do not invent trailing
          // registers the callee never takes: past the arguments a callee
          // takes, a register the block sets is scratch, and a hole below it
          // passes nothing.
          const bool PastArity =
              CalleeRegArgs >= 0 && K >= CalleeRegArgs && !OpenVariadicArity;
          const bool AllowLiveIn =
              !GoAssemblyFuncValueCall &&
              ((CalleeRegArgs >= 0 && K < CalleeRegArgs) || K < ReadPrefix ||
               // An untyped i386 kernel call can be variadic (stack only)
               // or use ECX as scratch. A hole before such a write does not
               // by itself establish an incoming parameter of this caller.
               // Existing parameters and explicit writes are still searched.
               (!LocalRegparm &&
                ((UnboundIndirect ? IndirectPrefix : MaxRegArg) >= K ||
                 StackForwards(K)) &&
                !PastArity)) &&
              takesIncomingRegister(IntParamRegs[K]);
          bool FromLiveIn = false;
          bool FoundDefinition = false;
          auto V =
              findReachingArgReg(Func, TRI, TheArch, Blk.Id, K, IntegerLayout,
                                 AllowLiveIn, &FromLiveIn, &FoundDefinition,
                                 static_cast<int>(OI), Fmt, &BlockIds);
          if (!V)
            break;
          // What only earlier calls left in the register is an argument only
          // where the callee is known to read it, and an import reached
          // through its slot takes only proven incoming values.
          if (!AllowLiveIn || CI.IsIndirect) {
            if (callLeftovers().contains(*V))
              break;
          }
          // An i386 import may take no register at all (cdecl, stdcall): an
          // entry value that reaches it only past an earlier call is what
          // that call left, even where the callee never writes the register.
          if (RegparmOnly && IsDirectImport && CalleeRegArgs < 0 &&
              !AllowLiveIn && !FoundDefinition &&
              (FromLiveIn || V->Kind == MedVar::Param) &&
              !incomingArgumentReachesCall(Ctx, K, /*CallsKeep=*/false))
            break;
          if (CI.IsIndirect && (FromLiveIn || V->Kind == MedVar::Param) &&
              (GoAssemblyFuncValueCall || !incomingArgumentReachesCall(Ctx, K)))
            break;
          // A direct callee's arity proves it reads a register, not that
          // this caller's entry value reaches it.  Calls and exceptional
          // roots break that provenance. Keep the required unknown operand
          // without promoting it into a fictitious forwarded parameter.
          if (!CI.IsIndirect && !FoundDefinition &&
              (FromLiveIn || V->Kind == MedVar::Param) &&
              !incomingArgumentReachesCall(Ctx, K)) {
            *V = MedVar::makeUnspecified(V->Size, TheArch);
            FromLiveIn = false;
          }
          // FromLiveIn means neither a definition nor a parameter reached
          // this slot. A later scratch write cannot fill that hole in an
          // untyped callback's prefix when the source entry is fixed.
          if (UnboundIndirect && FromLiveIn && Func.SourceParametersBound &&
              !Func.IsVariadic && !IntegerSummary && !Op.SourceCallHint &&
              TheArch == Arch::X64 && Img && isLinuxKernelTypeImage(*Img))
            break;
          // A function whose register parameters a contract proves takes no
          // other: an entry value it passes on beyond them is unknown, not a
          // forwarded parameter (MedFunc::ExactRegisterParameters).
          if (!CI.IsIndirect && !FoundDefinition &&
              Func.ExactRegisterParameters &&
              (FromLiveIn || V->Kind == MedVar::Param) &&
              llvm::none_of(Func.Params, [&](const MedVar &P) {
                return P.RegOff == V->RegOff;
              })) {
            *V = MedVar::makeUnspecified(V->Size, TheArch);
            FromLiveIn = false;
          }
          Found[K] = *V;
          FoundMask[K] = true;
          if (FromLiveIn) {
            PromoteParams.emplace(V->RegOff, *V);
            if (PromoteOrder.empty())
              PromoteOrder.assign(IntParamRegs.begin(), IntParamRegs.end());
            // This value is the caller's incoming parameter, not the CALL's
            // result register.  A tail forwarder commonly uses R0 for both;
            // leaving the argument as Reg R0 gives it the same SSA key as the
            // CALL output and lets the emitter's local definition shadow the
            // incoming value.  Preserve the register location, but make the
            // parameter provenance explicit for argument emission.
            Found[K].Kind = MedVar::Param;
            Found[K].Id = -1;
          }
        }

      // A register's incoming value passed on unchanged, which an entry
      // self-copy names, is the parameter it carries: a callee with its own
      // register order may take a register this function's own order lacks
      // (GCC's EAX where this function read only ECX and EDX, or stored
      // EAX), which this function then forwards as a live-in; and a
      // parameter so promoted has no register variable of its own.
      if (IntRegArgsApply && !Func.SkippedSSA && Convention &&
          !Convention->AlternateRegisterOrder.empty()) {
        const IntegerArgumentLayout Own = integerArgumentLayoutOf(Func, TRI);
        for (int K = 0; K < NumIntParamRegs && K < MaxArgs; ++K) {
          MedVar &V = Found[K];
          if (!FoundMask[K] || V.Kind != MedVar::Reg || V.SSAVer != 0 ||
              V.RegOff != IntParamRegs[K] || isDefinedValue(V))
            continue;
          const auto Param = llvm::find_if(Func.Params, [&](const MedVar &P) {
            return P.RegOff == V.RegOff;
          });
          const bool Forwarded =
              Param == Func.Params.end() && CI.ArgumentsInCalleeRegisterOrder &&
              K < CalleeRegArgs && Own.registerIndex(V.RegOff) < 0;
          if (Forwarded) {
            PromoteParams.emplace(V.RegOff, V);
            if (PromoteOrder.empty())
              PromoteOrder.assign(IntParamRegs.begin(), IntParamRegs.end());
          } else if (Param == Func.Params.end() || Param->Id >= 0) {
            continue;
          }
          V.Kind = MedVar::Param;
          V.Id = -1;
        }
      }

      // An earlier call in the block may have clobbered the register of the
      // first argument (a Win64 thiscall helper clobbers rcx).
      if (!CI.IsIndirect && !SummarizedIntegerOperands && Policy &&
          Policy->ResolveFirstArgAfterCall)
        Policy->ResolveFirstArgAfterCall(Ctx, Arg0FromInBlock);

      // A verified selector stub overwrites x1 before reading it. Even a
      // recovered caller value may be a call clobber or a stale PHI; do not
      // turn that unobserved value into a source read. This proof is separate
      // from a complete method signature and does not bind unknown calls.
      if (IsObjCMessageStub &&
          objcSelectorStubOverwritesCommand(*Img, CI.TargetAddr)) {
        Found[1] = MedVar::makeConst(0, static_cast<uint16_t>(TRI.PointerSize));
        FoundMask[1] = true;
      }

      // A stripped Mach-O no longer names its linker-specialized
      // `_objc_msgSend$selector` entries, so varArgFixedCount cannot derive
      // the fixed prefix from the symbol.  The call still identifies itself by
      // landing in __objc_stubs.  Its contiguous register setup is exactly the
      // fixed Objective-C prefix (receiver, _cmd, colon-counted arguments);
      // any outgoing stack run starts the variadic tail.  Preserve that split
      // so Darwin AArch64 does not misplace the tail after all eight registers.
      if (IsObjCMessageStub && DarwinVarArgBase < 0) {
        // The specialized stub itself materializes `_cmd` in x1, so callers
        // commonly leave that register unset.  Keep a placeholder slot in the
        // reconstructed signature: x2 must remain the first method argument,
        // and the placeholder is never observed because the original stub
        // overwrites it before tail-branching to objc_msgSend.
        if (NumIntParamRegs >= 2 && FoundMask[0] && !FoundMask[1]) {
          Found[1] =
              MedVar::makeConst(0, static_cast<uint16_t>(TRI.PointerSize));
          FoundMask[1] = true;
        }
        int Prefix = 0;
        while (Prefix < NumIntParamRegs && Prefix < MaxArgs &&
               FoundMask[Prefix])
          ++Prefix;
        if (Prefix >= 2)
          DarwinVarArgBase = Prefix;
      }

      // The same cross-block materialisation for an INDIRECT call: its arity is
      // unknown, but a found argN proves arg0..argN are all real, so fill any
      // gap BELOW the highest evidenced register argument from the value
      // reaching the call across the CFG.  This recovers a loop-carried
      // accumulator parked in arg0 (`for(...) acc = fp(acc, i)`) whose only
      // definition is the loop- header PHI in a dominating block — the
      // in-block-PHI scan above sees only the call block's own PHIs, which a
      // rotated -Oz loop leaves empty.  The below-highest bound keeps it from
      // inventing a trailing argument from an unrelated reaching write, so no
      // live-in fallback is allowed here.
      if (CI.IsIndirect && RegArgsApply) {
        int HiEvidenced = -1;
        for (int K = 0; K < MaxArgs; ++K)
          if (FoundMask[K])
            HiEvidenced = K;
        if (PositionalSlots && HasStackArg)
          HiEvidenced = std::max(HiEvidenced, NumIntParamRegs);
        for (int K = 0; K < HiEvidenced && K < MaxArgs; ++K) {
          if (FoundMask[K])
            continue;
          auto V =
              findReachingArgReg(Func, TRI, TheArch, Blk.Id, K, IntegerLayout,
                                 /*AllowUnknownLiveIn=*/false, nullptr, nullptr,
                                 static_cast<int>(OI), Fmt, &BlockIds);
          if (!V)
            continue;
          Found[K] = *V;
          FoundMask[K] = true;
        }
      }

      // The value an indirect call jumps to is its target, not an argument: a
      // register that only holds it (`ldr r1, [pc, r1]; blx r1`) ends the
      // register arguments unless an argument above it was set, or the
      // routine the call reaches takes that one (`cb(ctx, x, y, cb)` may pass
      // r3 and call through it): by its arity, or by the register arguments
      // its summary publishes (MedOp::CalleeRegisterArgs).
      if (CI.IsIndirect && Op.NumInputs >= 1 && !Op.Inputs[0].isConst()) {
        int Highest = -1;
        for (int K = 0; K < MaxArgs; ++K)
          if (FoundMask[K])
            Highest = K;
        const MedVar &Target = Op.Inputs[0];
        const bool RoutineTakesIt = ((UseExternalArity || UseVariableArity) &&
                                     Highest < CalleeRegArgs) ||
                                    Highest < Op.CalleeRegisterArgs;
        if (Highest >= 0 && !FromStackScan[Highest] && !RoutineTakesIt &&
            Found[Highest].Kind == Target.Kind &&
            Found[Highest].Id == Target.Id &&
            Found[Highest].SSAVer == Target.SSAVer) {
          FoundMask[Highest] = false;
          Found[Highest] = MedVar();
          CI.TargetRegisterArgIdx = Highest;
        }
      }
      // Go assigns its integer arguments to its registers in order, so for a
      // call into Go code the register that holds the target ends them,
      // whatever was set above it: RSI, which Go 1.21's map access loads the
      // seed into before RBX takes it, is no fifth argument of the hasher it
      // calls through RCX.
      if (GoRegisterCall && Op.NumInputs >= 1 && !Op.Inputs[0].isConst()) {
        const MedVar &Target = Op.Inputs[0];
        for (int K = 0; K < NumIntParamRegs && K < MaxArgs; ++K) {
          if (!FoundMask[K] || FromStackScan[K] ||
              Found[K].Kind != Target.Kind || Found[K].Id != Target.Id ||
              Found[K].SSAVer != Target.SSAVer)
            continue;
          for (int J = K; J < NumIntParamRegs && J < MaxArgs; ++J) {
            if (!FoundMask[J] || FromStackScan[J])
              continue;
            if (Found[J].Kind == MedVar::Param &&
                !PromotedBefore.count(Found[J].RegOff))
              PromoteParams.erase(Found[J].RegOff);
            FoundMask[J] = false;
            Found[J] = MedVar();
          }
          CI.TargetRegisterArgIdx = K;
          break;
        }
      }

      // The register that holds the target is no argument, unless a
      // forwarder hands on registers above it: those keep their places.
      if (IndirectTargetArgIdx && *IndirectTargetArgIdx >= 0 &&
          *IndirectTargetArgIdx < MaxArgs && FoundMask[*IndirectTargetArgIdx] &&
          *IndirectTargetArgIdx >= HandedOnRegisters - 1) {
        std::optional<int> ValueArgIdx = resolveIndirectTargetArgIdx(
            Blk, static_cast<int>(OI), TRI, Found[*IndirectTargetArgIdx],
            IntegerLayout);
        if (ValueArgIdx == IndirectTargetArgIdx) {
          FoundMask[*IndirectTargetArgIdx] = false;
          Found[*IndirectTargetArgIdx] = MedVar();
        }
      }

      // `call [vfptr+imm]` does not rewrite the object register in the call
      // block (the object was loaded in a predecessor).  Recover the vfptr
      // object as arg0; the convention may also pass a result buffer after
      // it.  Do not invent further arguments.
      if (CI.IsIndirect && RegArgsApply && Op.NumInputs >= 1) {
        // A C callback table can have exactly the same two-load shape as a
        // C++ vtable. Its address does not override an actual first argument
        // already reaching the call (including a literal such as f(8)), and
        // a first argument register that holds the target holds no object.
        if (!FoundMask[0] && CI.TargetRegisterArgIdx != 0)
          if (auto Obj = vtableCallObject(Func, Blk, static_cast<int>(OI),
                                          Op.Inputs[0], TRI, IntegerLayout, Fmt,
                                          BlockIds, VirtualReceiverWork)) {
            Found[0] = *Obj;
            FoundMask[0] = true;
          }
        if (Policy && Policy->TakeVirtualCallResultBuffer)
          Policy->TakeVirtualCallResultBuffer(Ctx);
      }

      // A stack-only call (StackOnlyCall above) takes no register argument:
      // drop any register value recovered for it, so FirstStackSlot is not
      // shifted and the stack scan maps outgoing stores to the correct
      // argument indices.
      if (StackOnlyCall) {
        for (int K = 0; K < MaxArgs; ++K)
          if (FoundMask[K] && !FromStackScan[K]) {
            FoundMask[K] = false;
            Found[K] = MedVar();
          }
      }

      // A linked Darwin import has no type information.  A partial contiguous
      // integer-register prefix followed by an outgoing stack run is the
      // observable ABI shape of a variadic call: fixed arguments occupy
      // x0..xN, while every unnamed argument starts at [sp].  Recover that
      // split before the stack scan so its slots are numbered from the fixed
      // prefix instead of after x7.  A non-variadic integer call only reaches
      // the stack after all eight integer registers, and an FP setup is kept
      // out of this integer-only inference.
      if (DarwinVarArgBase < 0 && VariadicOnStack && !CI.IsIndirect &&
          (IsDirectImport || IsRelocExtern) && !ExternalArity &&
          HasStackArgAtCallSP) {
        int Prefix = 0;
        while (Prefix < NumIntParamRegs && Prefix < MaxArgs &&
               FoundMask[Prefix])
          ++Prefix;
        bool HasFPSetup = false;
        for (int J = static_cast<int>(OI) - 1; J >= 0; --J) {
          const auto &Prev = Blk.Ops[J];
          if (isAbiRecoveryBarrier(Prev, /*RegistersOnly=*/true))
            break;
          if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size > 0 &&
              isFPValueReg(Prev.Output.RegOff)) {
            if (Prev.Opcode == NdOp::COPY && Prev.NumInputs >= 1 &&
                Prev.Inputs[0].Kind == MedVar::Reg &&
                Prev.Inputs[0].RegOff == Prev.Output.RegOff &&
                Prev.Inputs[0].Id == Prev.Output.Id &&
                Prev.Inputs[0].SSAVer == Prev.Output.SSAVer)
              continue; // entry live-in marker, not an outgoing FP argument
            HasFPSetup = true;
            break;
          }
        }
        if (!HasFPSetup && Prefix > 0 && Prefix < NumIntParamRegs)
          DarwinVarArgBase = Prefix;
      }

      // Darwin AArch64 variadic call: only the NumFixed fixed arguments travel
      // in registers (x0..x_{NumFixed-1}); every variadic argument is
      // stack-passed. Drop any register-scan slot at or past the fixed prefix
      // (a scratch register written between the two calls) so it cannot shadow
      // a variadic stack slot recovered below.
      if (DarwinVarArgBase >= 0)
        for (int K = DarwinVarArgBase; K < MaxArgs; ++K)
          if (FoundMask[K]) {
            FoundMask[K] = false;
            Found[K] = MedVar();
          }

      // A wide i386 argument that does not fit the remaining register
      // bank starts on the stack. In a mixed direct signature, a push
      // of the unused register is then a stack operand, not an extra
      // register argument which would displace the last stack word.
      if (LocalRegparm && CalleeRegArgs > 0 && CalleeArgs > CalleeRegArgs &&
          CalleeRegArgs < NumIntParamRegs && !OpenVariadicArity &&
          IntParamRegs == Convention->AlternateRegisterOrder) {
        for (int K = CalleeRegArgs; K < NumIntParamRegs; ++K) {
          if (FoundMask[K] && Found[K].Kind == MedVar::Param &&
              !PromotedBefore.count(Found[K].RegOff))
            PromoteParams.erase(Found[K].RegOff);
          FoundMask[K] = false;
          Found[K] = MedVar();
        }
      }

      int FirstStackSlot = 0;
      for (int K = 0; K < MaxArgs; ++K) {
        if (FoundMask[K])
          FirstStackSlot = K + 1;
        else
          break;
      }
      const bool StackAfterUsedRegisters =
          Convention && Convention->StackArgumentsFollowUsedRegisters;

      // FP/vector overflow stack arguments of an indirect call, keyed by their
      // byte offset from the call SP and recorded at the store granularity (a
      // 4-byte `float` / 8-byte `double`).  The 8-byte-slot model below
      // collapses two AAPCS64-packed floats into a single slot; this finer
      // record lets the FP-argument assembly recover every overflow value in
      // order (see the FP overflow run after the FP-register scan).
      std::map<int64_t, MedVar> FPStackByOff;

      // STORE byte positions and SUBBYTES numeric positions differ on a
      // big-endian target. Both local scanning and certified lanes use this
      // one projection, including a short final lane of a wide store.
      const auto ExtractStackLane = [&](const MedVar &Stored,
                                        unsigned MemoryOffset, unsigned Bytes,
                                        unsigned SlotBytes) {
        MedVar Lane;
        if (Bytes < Stored.Size) {
          Lane.Kind = MedVar::Temp;
          Lane.Id = FreshId++;
          Lane.SSAVer = 0;
          Lane.Size = static_cast<uint16_t>(Bytes);
          Lane.TheArch = TheArch;
          MedOp Sub;
          Sub.Opcode = NdOp::SUBBYTES;
          Sub.Addr = Op.Addr;
          Sub.Output = Lane;
          Sub.addInput(Stored);
          const unsigned NumericOffset =
              archLittleEndian(TheArch) ? MemoryOffset
                                        : Stored.Size - MemoryOffset - Bytes;
          Sub.addInput(MedVar::makeConst(NumericOffset, 4));
          CallLaneOps.push_back(std::move(Sub));
        } else {
          Lane = Stored;
        }
        if (Bytes < SlotBytes) {
          MedOp Widen;
          Widen.Opcode = NdOp::INT_ZEXT;
          Widen.Addr = Op.Addr;
          Widen.Output.Kind = MedVar::Temp;
          Widen.Output.Id = FreshId++;
          Widen.Output.TheArch = TheArch;
          Widen.Output.Size = static_cast<uint16_t>(SlotBytes);
          Widen.addInput(Lane);
          Lane = Widen.Output;
          CallLaneOps.push_back(std::move(Widen));
        }
        return Lane;
      };

      // Slot zero in memory follows any home area. Its logical index
      // follows the integer registers (the used prefix on i386, or the
      // fixed prefix for Darwin variadic calls).
      const int StackArgBase = StackAfterUsedRegisters ? FirstStackSlot
                               : DarwinVarArgBase >= 0
                                   ? DarwinVarArgBase
                                   : static_cast<int>(IntParamRegs.size());
      const int StackSlotBytes = CallLayout.SlotBytes;
      // The slot scan below rounds byte offsets down. Do not use such a
      // rounded position as proof that a word was initialized at its start.
      int64_t FirstUnalignedWord = MaxArgs;
      const libc::LibCVariadicForward *Print = nullptr;
      if (PushedWords && (IsDirectImport || IsIndirectImport) &&
          !PatchedCallee && !PrototypeArguments && !Op.SourceCallHint &&
          !Op.ScalarCallSignature && !Op.IntegerCallSignature &&
          !Op.IsTailCall && !IsTailJump && !CI.SourceCalleeType)
        Print = PushedWords->printfRoutine(CI);
      // A direct callee can read one stack word written in pieces. On
      // Darwin arm64, the end of a record and a following float can share
      // a word even when the stores use different register banks. A call
      // through an import slot can also use the byte origins to identify
      // a reloaded local, without assembling new arguments.
      struct StackByte {
        const MedVar *Source = nullptr;
        unsigned Offset = 0;
      };
      std::map<int, llvm::SmallVector<StackByte, 8>> PartialSlots;
      // The values wider than a word that a direct call passes whole, by the
      // word each starts at, and the words each takes: no other store fills
      // them.
      std::map<int, int> WholeValues;
      const auto InsideWholeValue = [&](int Slot) {
        const auto Next = WholeValues.lower_bound(Slot);
        return Next != WholeValues.begin() &&
               std::prev(Next)->first + std::prev(Next)->second > Slot;
      };
      const bool ColdSysVStack =
          ColdX64 && !CI.IsIndirect && !OpenVariadicArity && !PatchedCallee &&
          !Op.IsTailCall && CalleeArgs > NumIntParamRegs &&
          (CalleeRegArgs == NumIntParamRegs ||
           (ImportStackArgs && Op.CalleeRegisterArgs == NumIntParamRegs));
      const bool ColdRegparmStack = ColdPart && LocalRegparm && RegparmStack &&
                                    !OpenVariadicArity && !PatchedCallee &&
                                    !Op.IsTailCall;

      // For an indirect call the callee signature is unknown, so an argument
      // that happens to live in a callee-saved register (a loop-carried local
      // clang parked there) must NOT be filtered out as a register save.
      // Its incoming value, which a prologue saves (`stp x29, x30`,
      // `push {r11, lr}`), is no argument, and neither is the undefined
      // incoming value of a scratch register (an alignment `push rax`), nor
      // the word that code pushed to read its own address.
      const auto NoIndirectArgument = [&](const MedVar &Value) {
        return CI.IsIndirect &&
               (isIncomingRegisterSave(TRI, Fmt, Value, &Func) ||
                holdsUndefinedIncomingScratch(Func, TheArch, Fmt, Value) ||
                (Img && i386GetPcCall(*Img, Value)));
      };
      for (int J = static_cast<int>(OI) - 1; J >= StoreScanStart; --J) {
        auto &Prev = Blk.Ops[J];
        if (endsCallStackSetup(Prev))
          break;
        // The results an earlier Go call left in this frame
        // (storeGoStackCallResults) are an argument where a callee is known
        // to read their word: `g(f())` passes a result on in place, with no
        // store of its own.  A call through a pointer takes what was stored
        // for it, and no callee says it reads more.
        if (CI.IsIndirect &&
            storesGoStackCallResult(Blk.Ops, static_cast<size_t>(J)))
          break;
        if (Prev.Opcode != NdOp::STORE || Prev.NumInputs < 2 ||
            Prev.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          continue;

        const auto &AddrVar = Prev.Inputs[0];
        const auto RelativeOffset = CallRelativeStackOffset(AddrVar);
        if (!RelativeOffset || *RelativeOffset < 0 || IsFrameLocal(AddrVar))
          continue;
        const int64_t StackOff = *RelativeOffset;

        if (StackOff < CallLayout.CallStackBase)
          continue;
        const int64_t SlotOff = StackOff - CallLayout.CallStackBase;
        if (TheArch == Arch::AArch64 && CI.IsIndirect &&
            SlotOff % sizeof(uint64_t))
          FirstUnalignedWord =
              std::min<int64_t>(FirstUnalignedWord, SlotOff / sizeof(uint64_t));
        if (OpenStackWords &&
            StackArgBase + SlotOff / CallLayout.SlotBytes >= RequiredWords)
          continue;
        // Record an FP/vector-register-valued outgoing store at store
        // granularity so packed floats are not collapsed by the slot model.
        // The reverse scan visits later stores first; keep the first seen
        // (= last in program order, the value live at the call) per offset.
        if (CI.IsIndirect && holdsFPRegisterValue(Prev.Inputs[1]) &&
            FPStackByOff.find(StackOff) == FPStackByOff.end())
          FPStackByOff[StackOff] = Prev.Inputs[1];

        if (SlotOff / StackSlotBytes >= MaxArgs)
          continue;
        const int SlotIdx =
            StackArgBase + static_cast<int>(SlotOff / StackSlotBytes);

        if (NoIndirectArgument(Prev.Inputs[1]))
          continue;
        // A cold continuation inherits the parent's nonvolatile GPRs.
        // A word pushed for a proved stack parameter is an argument,
        // not a prologue save. Do not consume any word beyond the fixed
        // footprint, even when the surrounding pushes look identical.
        const bool RequiredKernelWord =
            ((Logger && TheArch == Arch::X86) ||
             (ColdRegparmStack && StackArgBase == CalleeRegArgs) ||
             (ColdSysVStack && StackArgBase == NumIntParamRegs &&
              SlotIdx < CalleeArgs)) &&
            SlotOff % StackSlotBytes == 0 && SlotIdx < RequiredWords &&
            Prev.Inputs[1].Size == StackSlotBytes;
        if (!CI.IsIndirect && !RequiredKernelWord &&
            isIncomingRegisterSave(TRI, Fmt, Prev.Inputs[1], &Func)) {
          // A prologue register save spills the callee-save register's
          // *incoming* (live-in, SSA version 0) value, as `push {r11, lr}`
          // spills the return address.  A non-zero version is a computed or
          // loop-carried value that merely lives in a callee-save register, so
          // it is a real outgoing argument — never filter those.
          uint64_t StoredReg = Prev.Inputs[1].RegOff;
          bool WasRedefined = false;
          for (int R = J - 1; R >= 0; --R) {
            auto &Def = Blk.Ops[R];
            if (Def.Output.Kind == MedVar::Reg &&
                Def.Output.RegOff == StoredReg && Def.Opcode != NdOp::COPY) {
              WasRedefined = true;
              break;
            }
            if (Def.Output.Kind == MedVar::Reg &&
                Def.Output.RegOff == StoredReg && Def.Opcode == NdOp::COPY &&
                Def.NumInputs >= 1 && !Def.Inputs[0].isConst()) {
              bool InputIsParam = false;
              for (int AI = 0; AI < MaxArgs; ++AI) {
                if (Def.Inputs[0].Kind == MedVar::Reg &&
                    regToIntArgIdx(Def.Inputs[0].RegOff) >= 0) {
                  InputIsParam = true;
                  break;
                }
              }
              if (InputIsParam)
                WasRedefined = true;
              break;
            }
          }
          if (!WasRedefined)
            continue;
        }

        if (SlotIdx >= 0 && SlotIdx < MaxArgs) {
          const MedVar &SV = Prev.Inputs[1];
          // The reload accounts for every write to this word. A narrow
          // store must not replace it during the local scan.
          if (JoinVariadicWords &&
              StackJoins.Reloads.count(StackOff - SlotOff % StackSlotBytes))
            continue;
          // Walk backwards: the first writer of each byte wins. Do not
          // reopen a slot already covered by a later whole-word store.
          // Whole stores normally require no byte map at all.
          if ((!CI.IsIndirect || Print) &&
              (SV.Size < StackSlotBytes || !PartialSlots.empty())) {
            int InSlot = static_cast<int>(SlotOff % StackSlotBytes);
            unsigned Read = 0;
            for (int K = SlotIdx; K < MaxArgs && Read < SV.Size; ++K) {
              const unsigned N =
                  std::min<unsigned>(StackSlotBytes - InSlot, SV.Size - Read);
              if (N < static_cast<unsigned>(StackSlotBytes) && !FoundMask[K])
                PartialSlots.try_emplace(K, StackSlotBytes);
              auto It = PartialSlots.find(K);
              if (It != PartialSlots.end()) {
                auto &Bytes = It->second;
                for (unsigned I = 0; I < N; ++I)
                  if (!Bytes[InSlot + I].Source)
                    Bytes[InSlot + I] = {&SV, Read + I};
              }
              Read += N;
              InSlot = 0;
            }
          }
          // A store inside a slot can supply bytes for a complete value
          // but cannot establish a separate scalar argument.
          if (JoinVariadicWords && SlotOff % StackSlotBytes)
            continue;
          int Lanes = StackSlotBytes > 0 && SV.Size > StackSlotBytes
                          ? (SV.Size + StackSlotBytes - 1) / StackSlotBytes
                          : 1;
          // A single wide store covering several outgoing 4-byte slots is split
          // into one argument per slot when the callee takes a scalar at
          // every covered slot. An import's fixed integer contract applies
          // through its IAT as well as through a direct call. Unknown and
          // floating indirect signatures still keep a wide value whole. The
          // slot an x87 `fstp tbyte` ends in takes its last two bytes, and
          // padding passed as zero.
          const bool ScalarSlots =
              !CI.IsIndirect || (IsIndirectImport && UseExternalArity &&
                                 ExternalArity->FpArgs == 0);
          const bool SplitWide = Lanes > 1 && ScalarSlots && CalleeArgs >= 0 &&
                                 SlotIdx + Lanes <= CalleeArgs &&
                                 SlotIdx + Lanes <= MaxArgs;
          // Where nothing says how many words a direct callee takes, as past
          // a variadic one's named parameters, the value still fills each
          // word it was stored to. A double or a long double alone in its
          // words is one argument. One that a later store wrote a word of,
          // or that a vector register held several arguments in, passes them
          // word by word.
          const bool FillsWords =
              Lanes > 1 && !SplitWide && !CI.IsIndirect &&
              (CalleeArgs < 0 || HeaderVariadic || OpenVariadicArity) &&
              SlotOff % StackSlotBytes == 0 && SlotIdx + Lanes <= MaxArgs;
          bool Whole = FillsWords && SV.Size <= x86reg::FPURegSize &&
                       !(Convention && Convention->PairAlignedWideArguments &&
                         SlotOff % (2 * StackSlotBytes) != 0);
          for (int L = 0; Whole && L < Lanes; ++L)
            Whole = !FoundMask[SlotIdx + L] && !InsideWholeValue(SlotIdx + L);
          if (Whole) {
            Found[SlotIdx] = SV;
            FoundMask[SlotIdx] = true;
            FromStackScan[SlotIdx] = true;
            WholeValues.emplace(SlotIdx, Lanes);
          } else if (SplitWide || FillsWords) {
            for (int L = 0; L < Lanes; ++L) {
              // The reverse scan already owns any later overwrite of this
              // lane; that does not hide the other lanes of the wide store.
              if (FoundMask[SlotIdx + L] || InsideWholeValue(SlotIdx + L))
                continue;
              const int Bytes =
                  std::min<int>(StackSlotBytes, SV.Size - L * StackSlotBytes);
              const MedVar Lane = ExtractStackLane(SV, L * StackSlotBytes,
                                                   Bytes, StackSlotBytes);
              Found[SlotIdx + L] = Lane;
              FoundMask[SlotIdx + L] = true;
              FromStackScan[SlotIdx + L] = true;
            }
          } else if (!FoundMask[SlotIdx] && !InsideWholeValue(SlotIdx)) {
            Found[SlotIdx] = SV;
            FoundMask[SlotIdx] = true;
            FromStackScan[SlotIdx] = true;
          }
        }
      }

      for (const auto &[Offset, Value] : ReachingStackStores) {
        const int64_t Slot =
            StackArgBase +
            (Offset - CallLayout.CallStackBase) / CallLayout.SlotBytes;
        if (Slot < 0 || Slot >= MaxArgs || FoundMask[Slot] ||
            InsideWholeValue(static_cast<int>(Slot)))
          continue;
        if (NoIndirectArgument(Value))
          continue;
        Found[Slot] = Value;
        FoundMask[Slot] = true;
        FromStackScan[Slot] = true;
      }
      std::vector<std::optional<MedVar>> JoinedValues(StackJoins.Nodes.size());
      const auto Materialize = [&](auto &&Self, size_t Index,
                                   bool Format) -> MedVar {
        if (JoinedValues[Index])
          return *JoinedValues[Index];
        const auto &Node = StackJoins.Nodes[Index];
        PhiNode Join;
        // Each edge keeps its original store width; no absent byte is filled.
        Join.Output.Kind = MedVar::Temp;
        Join.Output.Id = FreshId++;
        Join.Output.Size = Node.Bytes;
        Join.Output.TheArch = TheArch;
        for (const auto &[Predecessor, Value] : Node.Args) {
          const auto *Scalar = std::get_if<MedVar>(&Value);
          MedVar Arg =
              Scalar ? *Scalar : Self(Self, std::get<size_t>(Value), Format);
          // All leaves of this format slot proved the same arity. Mark
          // only the PHI inputs created for this call, never the stores.
          if (Format && Arg.isConst() &&
              Arg.Provenance == ConstantAddressProvenance::Unknown)
            Arg.Provenance = Arg.ConstVal
                                 ? ConstantAddressProvenance::DataAddress
                                 : ConstantAddressProvenance::Scalar;
          Join.Args.emplace_back(Predecessor, Arg);
        }
        const MedVar Output = Join.Output;
        // The proof's block index remains valid: ABI recovery changes only
        // operations and PHIs. Children are materialized before their users.
        const auto Owner = BlockIds.first(Node.BlockId) - Func.Blocks.data();
        Func.Blocks[Owner].Phis.push_back(std::move(Join));
        JoinedValues[Index] = Output;
        return Output;
      };
      // Both the ordinary stack search and the pushed-word search can
      // find a join. Only the proved format root can label its inputs.
      const auto MaterializeSlot = [&](size_t Index) {
        return Materialize(Materialize, Index, FormatJoin == Index);
      };
      bool MaterializedJoin = false;
      for (const auto &[Offset, Index] : StackJoins.Slots) {
        const int64_t Slot =
            StackArgBase +
            (Offset - CallLayout.CallStackBase) / CallLayout.SlotBytes;
        if (Slot < 0 || Slot >= MaxArgs || Slot >= RequiredWords ||
            InsideWholeValue(static_cast<int>(Slot)) ||
            (FoundMask[Slot] && !NeedsStackBoundary))
          continue;
        Found[Slot] = MaterializeSlot(Index);
        FoundMask[Slot] = true;
        FromStackScan[Slot] = true;
        MaterializedJoin = true;
      }
      // A later partial store replaces only its own bytes, including
      // when it starts at the low end of a previously complete word.
      // The ordinary composite-word builder below owns the byte order.
      if (KernelAAPCS64 && RecoverStackJoins && !PartialSlots.empty()) {
        std::optional<OverlaySlots> Reloads;
        for (auto &[Slot, Bytes] : PartialSlots) {
          if (Slot < StackArgBase || Slot >= RequiredWords || Slot >= MaxArgs ||
              !FromStackScan[Slot] || !FoundMask[Slot] ||
              llvm::all_of(Bytes, [](StackByte B) { return B.Source; }))
            continue;
          const int64_t Offset =
              CallLayout.CallStackBase + (Slot - StackArgBase) * StackSlotBytes;
          // Both containers keep their addresses through reconstruction:
          // JoinedValues is sized from the proof; the store map is final.
          const MedVar *Carrier = nullptr;
          if (auto J = StackJoins.Slots.find(Offset);
              J != StackJoins.Slots.end() &&
              StackJoins.Nodes[J->second].Bytes == StackSlotBytes) {
            MaterializeSlot(J->second);
            Carrier = &*JoinedValues[J->second];
            MaterializedJoin = true;
          } else if (auto V = ReachingStackStores.find(Offset);
                     V != ReachingStackStores.end() &&
                     V->second.Size == StackSlotBytes) {
            Carrier = &V->second;
          }
          if (Carrier) {
            for (unsigned I = 0; I < Bytes.size(); ++I)
              if (!Bytes[I].Source)
                Bytes[I] = {Carrier, I};
            continue;
          }
          if (Bytes.front().Source) {
            if (!Reloads)
              Reloads = kernelStackOverlays(Ctx, RequiredWords - StackArgBase,
                                            FrameLocalLeafCallees);
            const auto A = Reloads->find(Offset);
            if (A == Reloads->end())
              continue;
            if (A->second) {
              MedOp Load;
              Load.Opcode = NdOp::LOAD;
              Load.Addr = Op.Addr;
              Load.OriginSeq = Op.OriginSeq;
              Load.Output.Kind = MedVar::Temp;
              Load.Output.Id = FreshId++;
              Load.Output.Size = StackSlotBytes;
              Load.Output.TheArch = TheArch;
              Load.addInput(*A->second);
              Found[Slot] = Load.Output;
              CallLaneOps.push_back(std::move(Load));
              Bytes.clear();
              continue;
            }
          }
          // Neither an interior store nor a low overwrite of an opaque
          // outgoing word supplies the missing bytes.
          Found[Slot] = {};
          FoundMask[Slot] = FromStackScan[Slot] = false;
        }
      }
      if (MaterializedJoin)
        StackDeltas.invalidate();
      if (PushedWords) {
        // Every word this call is known to take, and past them, where nobody
        // says how many it takes, what was pushed for it.
        const int64_t SlotBytes = CallLayout.SlotBytes;
        const bool Variadic = HeaderVariadic || OpenVariadicArity;
        const bool Counted = CalleeArgs >= 0 && !Variadic;
        const int Known = std::max(CalleeArgs, StackArgBase);
        int End = Counted ? std::min(Known, MaxArgs) : MaxArgs;
        std::optional<int64_t> Bytes;
        if (Counted && !(UseExternalArity && ExternalArity->FpArgs > 0))
          Bytes = (Known - StackArgBase) * SlotBytes;
        PushedWords->record(Blk, OI, Bytes, Counted || Variadic);

        bool Joined = false;
        const auto Find =
            [&](int Slot) -> std::optional<PushedCallWords::Reaching> {
          const bool Taken = Slot < CalleeArgs;
          const int64_t Place = CallSpDelta + CallLayout.CallStackBase +
                                (Slot - StackArgBase) * SlotBytes;
          const auto Accepts = [&](const MedVar &Value) {
            return !NoIndirectArgument(Value) &&
                   !isIncomingRegisterSave(TRI, Fmt, Value, &Func) &&
                   !(Img && i386GetPcCall(*Img, Value)) &&
                   (Taken ||
                    !holdsUndefinedIncomingScratch(Func, TheArch, Fmt, Value));
          };
          // Only Windows compilers compute one argument between two pushes
          // without knowing the callee, whose words its cleanup then counts.
          // Elsewhere a cleanup can be merged with the padding of the next
          // call, and is no bound.
          // Beyond the initial stack-store proof, a format can require
          // a word stored on every predecessor into a reserved slot, not
          // just a push. Keep the spill, scratch and nested-call checks.
          const bool FormatTail = LoggerWords && Slot < RequiredWords &&
                                  Slot - StackArgBase >= ProbedStackSlots;
          const PushedCallWords::Terms Wanted{
              /*Pushed=*/!Taken && !FormatTail,
              /*KnownCallees=*/!Taken && Fmt != BinaryFormat::COFF, Accepts};
          if (!Taken && ownPlaces().anyIn(Place, SlotBytes))
            return std::nullopt;
          auto Reaching =
              PushedWords->reaching(Blk, OI, Place, Wanted, StackJoins);
          if (!Taken && Reaching && PushedWords->takenLater(Blk, OI, Place))
            return std::nullopt;
          return Reaching;
        };
        if (!HaveCallSpDelta || IsTailJump || Op.IsTailCall)
          End = 0;
        for (int K = StackArgBase; K < End; ++K) {
          if (FoundMask[K] || InsideWholeValue(K))
            continue;
          const auto Reaching = Find(K);
          if (!Reaching) {
            if (K >= CalleeArgs)
              break;
            continue;
          }
          const MedVar &Value = Reaching->Value;
          // As in the call's own block, a double alone in its words is one
          // argument where nothing gives each of them a position.
          const int Lanes = static_cast<int>(Value.Size / SlotBytes);
          bool Whole = K >= CalleeArgs && !Reaching->Join && Lanes > 1 &&
                       !Reaching->Offset && Value.Size % SlotBytes == 0 &&
                       Value.Size <= x86reg::FPURegSize && K + Lanes <= End;
          for (int L = 1; Whole && L < Lanes; ++L) {
            const auto Next = FoundMask[K + L] ? std::nullopt : Find(K + L);
            Whole = Next && !Next->Join && Next->Value == Value &&
                    Next->Offset == L * SlotBytes;
          }
          if (Reaching->Join) {
            JoinedValues.resize(StackJoins.Nodes.size());
            Found[K] = MaterializeSlot(*Reaching->Join);
            Joined = true;
          } else if (Whole || Value.Size == SlotBytes) {
            Found[K] = Value;
          } else {
            Found[K] =
                ExtractStackLane(Value, Reaching->Offset, SlotBytes, SlotBytes);
          }
          FoundMask[K] = true;
          FromStackScan[K] = true;
          if (Whole)
            WholeValues.emplace(K, Lanes);
        }
        if (Joined)
          StackDeltas.invalidate();
      }

      // A call that takes every argument from the stack is passed nothing by
      // what a scratch register held at entry where this function takes no
      // parameter in it: the alignment `push eax` above a call's arguments
      // stores what no caller set.  Nor is a call to a variadic routine of
      // the image by a scratch register's undefined incoming value (the
      // alignment `push rax`, UndefinedScratchSlot).  On top of the arguments
      // such a slot is dropped; below one it keeps its place, as zero.
      if ((StackOnlyCall && !CheckedStackCall && !CI.IsIndirect) ||
          UndefinedScratchSlots) {
        // Version zero alone does not make an entry value: a call's result
        // can be bound to a fresh variable that no rename touched.
        auto unsetIncoming = [&](const MedVar &V) {
          if (UndefinedScratchSlots)
            return UndefinedScratchSlot(V);
          if (V.Kind != MedVar::Reg || V.SSAVer != 0 || V.Size == 0 ||
              V.Size > TRI.PointerSize || TRI.isStackPointer(V.RegOff) ||
              TRI.isCalleeSaveReg(V.RegOff) || TRI.isLinkRegister(V.RegOff) ||
              TRI.isVectorReg(V.RegOff) || isDefinedValue(V))
            return false;
          return llvm::none_of(Func.Params, [&](const MedVar &P) {
            return P.RegOff != kNoParamReg && P.RegOff < V.RegOff + V.Size &&
                   V.RegOff < P.RegOff + std::max<uint16_t>(P.Size, 1);
          });
        };
        // In a regparm kernel an incoming register may have no use except
        // its push for an asmlinkage call. Keep a complete word only where
        // the fixed callee consumes the slot. Forward below then binds the
        // original entry register, not the outgoing cdecl position.
        const auto ForwardedWord = [&](int K, const MedVar &V) {
          return KernelStackPrefix && K < CalleeArgs && !HeaderVariadic &&
                 !OpenVariadicArity && V.Size == TRI.PointerSize &&
                 LocalRegparm && MayForwardRegparm && RegparmInput(V);
        };
        bool OnTop = true;
        for (int K = MaxArgs - 1; K >= 0; --K) {
          if (!FoundMask[K] || !FromStackScan[K])
            continue;
          if (ForwardedWord(K, Found[K]) ||
              (LoggerWords && static_cast<size_t>(K) < *LoggerWords &&
               Found[K].Size == 4) ||
              !unsetIncoming(Found[K])) {
            OnTop = false;
          } else if (OnTop) {
            FoundMask[K] = false;
            FromStackScan[K] = false;
            Found[K] = MedVar();
          } else {
            Found[K] =
                MedVar::makeConst(0, static_cast<uint16_t>(TRI.PointerSize));
          }
        }
      }

      // Rebuild only composite words. A lone narrow scalar retains its
      // own width. Contiguous bytes from a store share one extraction.
      for (const auto &[Slot, Bytes] : PartialSlots) {
        if (CI.IsIndirect || !FromStackScan[Slot] || !FoundMask[Slot] ||
            (!HeaderVariadic && CalleeArgs >= 0 && Slot >= CalleeArgs))
          continue;
        const auto First =
            llvm::find_if(Bytes, [](StackByte B) { return B.Source; });
        if (First == Bytes.end() || llvm::none_of(Bytes, [&](StackByte B) {
              return B.Source && B.Source != First->Source;
            }))
          continue;
        const auto Emit = [&](NdOp Opcode, const MedVar &L, const MedVar &R) {
          MedOp Part;
          Part.Opcode = Opcode;
          Part.Addr = Op.Addr;
          Part.Output.Kind = MedVar::Temp;
          Part.Output.Id = FreshId++;
          Part.Output.Size = CallLayout.SlotBytes;
          Part.Output.TheArch = TheArch;
          Part.addInput(L);
          Part.addInput(R);
          const MedVar Result = Part.Output;
          CallLaneOps.push_back(std::move(Part));
          return Result;
        };
        std::optional<MedVar> Acc;
        for (unsigned I = 0; I < Bytes.size();) {
          const auto &[Source, Offset] = Bytes[I];
          if (!Source) {
            ++I;
            continue;
          }
          unsigned End = I + 1;
          while (End < Bytes.size() && Bytes[End].Source == Source)
            ++End;
          MedVar Term =
              ExtractStackLane(*Source, Offset, End - I, StackSlotBytes);
          const unsigned Shift =
              archLittleEndian(TheArch) ? I : StackSlotBytes - End;
          if (Shift != 0)
            Term = Emit(NdOp::INT_LEFT, Term, MedVar::makeConst(Shift * 8, 4));
          Acc = Acc ? Emit(NdOp::INT_OR, *Acc, Term) : Term;
          I = End;
        }
        Found[Slot] = *Acc;
      }
      // Walk transparent predecessor blocks until the last outgoing store. A
      // synthetic PHI is inserted at each join so recovered values dominate
      // the eventual call without treating unrelated stack writes as args.
      if (!CI.IsIndirect && DarwinVarArgBase >= 0 && Blk.Preds.size() > 1 &&
          TRI.PointerSize > 0 && HaveCallSpDelta) {
        for (int Slot = 0; Slot < MaxArgs - DarwinVarArgBase; ++Slot) {
          const int ArgIdx = DarwinVarArgBase + Slot;
          if (ArgIdx < 0 || ArgIdx >= MaxArgs || FoundMask[ArgIdx])
            continue;
          const auto TargetOffset = safety::detail::checkedStackOffset(
              CallSpDelta, static_cast<int64_t>(Slot) * TRI.PointerSize,
              /*Subtract=*/false);
          if (!TargetOffset)
            continue;
          std::function<std::optional<MedVar>(int, std::set<int> &)> Resolve =
              [&](int BlockId, std::set<int> &Active) -> std::optional<MedVar> {
            if (!Active.insert(BlockId).second)
              return std::nullopt;
            MedBlock *Block = nullptr;
            for (auto &Candidate : Func.Blocks)
              if (Candidate.Id == BlockId) {
                Block = &Candidate;
                break;
              }
            if (!Block) {
              Active.erase(BlockId);
              return std::nullopt;
            }
            const int Boundary = BlockId == Blk.Id
                                     ? static_cast<int>(OI)
                                     : static_cast<int>(Block->Ops.size());
            for (int J = Boundary - 1; J >= 0; --J) {
              const MedOp &Candidate = Block->Ops[J];
              if (endsCallStackSetup(Candidate)) {
                Active.erase(BlockId);
                return std::nullopt;
              }
              if (Candidate.Opcode != NdOp::STORE || Candidate.NumInputs < 2 ||
                  Candidate.MemoryAddressSpace != NdMemoryAddressSpace::Default)
                continue;
              auto D = StackDeltas.query(Candidate.Inputs[0]);
              if (D && *D == *TargetOffset) {
                MedVar Value = Candidate.Inputs[1];
                Active.erase(BlockId);
                return Value;
              }
            }
            if (Block->Preds.empty()) {
              Active.erase(BlockId);
              return std::nullopt;
            }
            std::vector<std::pair<int, MedVar>> Incoming;
            for (int PredId : Block->Preds) {
              auto Value = Resolve(PredId, Active);
              if (!Value) {
                Active.erase(BlockId);
                return std::nullopt;
              }
              Incoming.emplace_back(PredId, *Value);
            }
            MedVar Merged = Incoming.front().second;
            bool Same = true;
            for (const auto &[PredId, Value] : Incoming) {
              (void)PredId;
              if (Value != Merged) {
                Same = false;
                break;
              }
            }
            if (!Same) {
              Merged.Kind = MedVar::Temp;
              Merged.Id = FreshId++;
              Merged.SSAVer = 0;
              Merged.Size = static_cast<uint16_t>(TRI.PointerSize);
              Merged.TheArch = TheArch;
              PhiNode Merge;
              Merge.Output = Merged;
              Merge.Args = std::move(Incoming);
              Block->Phis.push_back(std::move(Merge));
              StackDeltas.invalidate();
            }
            Active.erase(BlockId);
            return Merged;
          };
          std::set<int> Active;
          auto Value = Resolve(Blk.Id, Active);
          if (!Value)
            continue;
          Found[ArgIdx] = *Value;
          FoundMask[ArgIdx] = true;
          FromStackScan[ArgIdx] = true;
        }
      }
      // Tail-call forwarder: the callee's stack arguments are passed straight
      // through from this function's own incoming stack frame (the original
      // `jmp callee`, rewritten to CALL+RETURN, reuses it), so no store exists
      // for the scan above to find.  When the call is in tail position — its
      // result register is immediately returned — recover each still-missing
      // stack-argument slot the callee takes as this function's incoming stack
      // parameter and surface it as a parameter (the stack dual of the
      // passed-through register arguments above).
      bool IsTailReturn = static_cast<size_t>(OI) + 1 < Blk.Ops.size() &&
                          Blk.Ops[OI + 1].Opcode == NdOp::RETURN &&
                          Blk.Ops[OI + 1].NumInputs >= 1 &&
                          Blk.Ops[OI + 1].Inputs[0].Kind == MedVar::Reg &&
                          Blk.Ops[OI + 1].Inputs[0].RegOff == Op.Output.RegOff;

      // An ordinary (non-tail-branch) wrapper has its frame teardown between
      // BLR and RET.  It still forwards the call result when no intervening op
      // replaces either ABI return register.  Keep this broader predicate
      // separate from IsTailReturn: only the FP-result repair needs it; stack
      // and live-in argument promotion remain restricted to proven tail calls.
      bool ForwardsCallResult = IsTailReturn;
      if (!ForwardsCallResult)
        for (size_t I = OI + 1; I < Blk.Ops.size(); ++I) {
          const MedOp &After = Blk.Ops[I];
          if (After.Opcode == NdOp::RETURN) {
            ForwardsCallResult = true;
            break;
          }
          if (isAbiRecoveryBarrier(After, /*RegistersOnly=*/true))
            break;
          if (After.Output.Kind == MedVar::Reg &&
              (After.Output.RegOff == TRI.IntReturnReg ||
               After.Output.RegOff == TRI.FPReturnReg))
            break;
        }

      // A pure tail-call forwarder to a scalar-FP-returning callee returns that
      // callee's FP value; the rewritten tail-call CALL nominally writes the
      // integer return register, so record the forwarding CALL here and rewire
      // its result + the RETURN that reads it to the FP return register after
      // argument recovery.  The forwarder's FP return type was set on Func by
      // the Pipeline forwarder pass (libc via libcArity, intra-module via the
      // callee's recovered ReturnType) -- inferReturnType ran before call
      // recovery and could not see it.
      if (ForwardsCallResult && Func.ReturnType &&
          Func.ReturnType->Kind == NdTypeKind::Float && !Func.FPReturnViaX87 &&
          !(Op.Output.Kind == MedVar::Reg &&
            TRI.isX87StackReg(Op.Output.RegOff))) {
        ForwarderFPRetSize = Func.ReturnType->Size ? Func.ReturnType->Size : 8;
        ForwarderFPRetBlk = Blk.Id;
        ForwarderFPRetCallAddr = Op.Addr;
      }
      // The callee's stack arguments start after the registers this call
      // uses where they follow the used registers (i386), and this
      // function's own incoming stack arguments after its register
      // parameters; elsewhere both start at the fixed register count.
      const int CalleeStackBase =
          StackAfterUsedRegisters ? FirstStackSlot : NumIntParamRegs;
      // A fixed prototype can exhaust its register arguments before the stack
      // begins (e.g. a SysV MEMORY-class record after two pointers).
      const bool PrototypeRegisterPadding =
          PrototypeArguments && !HeaderVariadic && !OpenVariadicArity &&
          !StackAfterUsedRegisters && Op.CalleeRegisterArgs >= 0 &&
          Op.CalleeRegisterArgs < NumIntParamRegs &&
          Op.CalleeStackArgs > NumIntParamRegs;
      int CallerStackBase = NumIntParamRegs;
      if (StackAfterUsedRegisters) {
        CallerStackBase = 0;
        for (const MedVar &Param : Func.Params)
          if (Param.RegOff != kNoParamReg && !TRI.isX87StackReg(Param.RegOff))
            ++CallerStackBase;
        // A tail forwarder may gain its integer parameters only at the end
        // of this pass. Number its incoming stack slots after that same
        // prospective prefix now; otherwise a later pass adds the slot a
        // second time under its corrected index.
        IntegerArgumentLayout CallerLayout = DefaultIntegerLayout;
        if (!Func.IntegerArgumentRegisters.empty())
          CallerLayout.Registers = Func.IntegerArgumentRegisters;
        else if (!PromoteOrder.empty())
          CallerLayout.Registers = PromoteOrder;
        int MaxPromoted = -1;
        for (const auto &Promoted : PromoteParams)
          MaxPromoted =
              std::max(MaxPromoted, CallerLayout.registerIndex(Promoted.first));
        for (int K = 0; K <= MaxPromoted; ++K)
          if (llvm::none_of(Func.Params, [&](const MedVar &Param) {
                return Param.RegOff == CallerLayout.Registers[K];
              }))
            ++CallerStackBase;
      }
      if (IsTailJump &&
          (!CI.IsIndirect || ImportStackArgs || UseExternalArity ||
           UseVariableArity) &&
          !OpenVariadicArity && CalleeArgs > CalleeStackBase) {
        for (int K = CalleeStackBase; K < CalleeArgs && K < MaxArgs; ++K) {
          if (FoundMask[K])
            continue;
          // A jump through an import slot at entry forwards the incoming
          // stack unchanged, even when the last register position is padding.
          const bool AcrossRegisterPadding =
              K == CalleeStackBase && PrototypeRegisterPadding &&
              IsIndirectImport &&
              beginsWithTailTransfer(Img, Func.Entry, Op.Addr);
          if (K > 0 && !FoundMask[K - 1] && !AcrossRegisterPadding)
            break;
          const int Incoming = CallerStackBase + (K - CalleeStackBase);
          MedVar P;
          P.Kind = MedVar::Param;
          P.Id = Incoming;
          P.RegOff = kNoParamReg;
          P.Size = CallLayout.SlotBytes;
          P.TheArch = TheArch;
          Found[K] = P;
          FoundMask[K] = true;
          // A stack argument, assembled after any register arguments.
          FromStackScan[K] = true;
          PromoteStackParams.insert(Incoming);
        }
      }

      // --- Recover floating-point / vector arguments (XMM0-7 / V0-7) ---
      // These use an argument-register class with an index independent of the
      // integer arguments, so `double f(double,double)` takes no integer
      // argument at all.  Each is the value reaching its FP-argument register
      // at the call site (closest in-block write, including a preceding call's
      // FP return; else a loop-carried block PHI), bounded by the callee's FP
      // arity.
      //
      // Skip this for a Darwin AArch64 variadic libc callee: the printf/scanf
      // family takes no floating-point *fixed* argument and passes every
      // variadic argument -- doubles included -- on the stack, where the stack
      // scan recovers them (as the i64 bit pattern, exactly what printf reads).
      // Probing V0..V7 here would pick up a caller-saved register left by a
      // preceding call (e.g. a `double poly(...)` return spilled to the
      // outgoing stack slot) and inject it as a spurious FP argument, shifting
      // the real variadic arguments so the callee reads the wrong slots
      // (printf("p[%d]=%.3f", i, v) then prints "p[0]=0.000").
      std::vector<MedVar> FoundFP;
      std::vector<uint64_t> FPRegs;
      // System V's variadic vector operands were bound before SSA using
      // the call's AL upper bound. Copies may no longer have a register
      // identity; retain the exact operands and complete carrier bytes.
      if ((HeaderVariadic || SummarizedVariadicVectors) && Convention &&
          Convention->VectorArgumentsFromCalleeSummary &&
          Op.CalleeRegisterArgs >= 0 && Op.CalleeVectorArgs > 0 &&
          Op.CalleeVectorArgs <= static_cast<int>(FPParamRegs.size()) &&
          unsigned(1 + Op.CalleeRegisterArgs + Op.CalleeVectorArgs) <=
              Op.NumInputs) {
        for (int K = 0; K < Op.CalleeVectorArgs; ++K)
          FoundFP.push_back(Op.Inputs[1 + Op.CalleeRegisterArgs + K]);
        FPRegs.assign(FPParamRegs.begin(),
                      FPParamRegs.begin() + Op.CalleeVectorArgs);
      }
      // Where they share the integer ones' positions, those hold them.
      if (BoundVectorOperands && !Op.CalleeVectorSlots) {
        for (int K = 0; K < Op.CalleeVectorArgs; ++K)
          FoundFP.push_back(Op.Inputs[1 + Op.CalleeRegisterArgs + K]);
        FPRegs.assign(FPParamRegs.begin(),
                      FPParamRegs.begin() + Op.CalleeVectorArgs);
      }
      // Win64's integer and floating registers share argument positions.
      const bool PositionalFP =
          PositionalSlots && !CI.ArgumentsInCalleeRegisterOrder;
      bool HasPositionalScalar = Win64Stack && CI.IsIndirect && BoundPositions;
      // The pre-SSA read summary already proves a complete scalar register
      // prefix with no vector inputs. Missing omitted-callee FP metadata
      // cannot turn residual vector state into another argument. A count-only
      // or unknown vector contract (-1) still uses the ordinary recovery.
      // AAPCS32 uses the base convention for every variadic call, even
      // in a VFP image. A live D register can be the very value already
      // passed in a pair of core registers, not another argument.
      const bool BaseVariadic = TheArch == Arch::ARM && OpenVariadicArity;
      // A hard-float PLT call may reach a definition in this same image.
      // Its proven slot supplies the register layout as well as the integer
      // prefix. The stub's own live-ins say nothing about the arguments.
      const bool LocalFPStub = TheArch == Arch::ARM && IsDirectImport &&
                               UseVariableArity && !UseExternalArity &&
                               !OpenVariadicArity && !PatchedCallee &&
                               !PrototypeArguments && !CoreRegisterFloats;
      const va_t FPEntry = LocalFPStub ? VariableEntry : CI.TargetAddr;
      const bool NoVectorArguments =
          BaseVariadic || ((SummarizedIntegerOperands || BoundPositions) &&
                           Op.CalleeVectorArgs == 0);
      if (RegArgsApply && !FPParamRegs.empty() && DarwinVarArgBase < 0 &&
          !CoreRegisterFloats && !HeaderVariadic &&
          !SummarizedVariadicVectors && !BoundVectorOperands &&
          !NoVectorArguments) {
        // The FP-argument registers to probe, in ABI order.  Default to the
        // architecture's FP parameter registers (XMM0-7 / V0-7 / ARM D0-7); for
        // a direct call whose callee's exact FP layout is known, use it instead
        // so an ARM `float`-argument callee is recovered at s0,s1,.. (not
        // d0,d1) — the high-half S registers (s1=0x104) alias no D-register
        // slot.
        FPRegs.assign(FPParamRegs.begin(), FPParamRegs.end());
        if (!CI.IsIndirect && !IsRelocExtern && CalleeFPRegs) {
          auto RIt = CalleeFPRegs->find(FPEntry);
          if (RIt != CalleeFPRegs->end() && !RIt->second.empty())
            FPRegs = RIt->second;
        }
        if (GoRegisterCall) {
          const llvm::ArrayRef<uint64_t> GoFloats =
              goFloatArgumentRegisters(TheArch);
          FPRegs.assign(GoFloats.begin(), GoFloats.end());
        }
        if (GoStackIndirectCall)
          FPRegs.clear();
        int FPLimit = static_cast<int>(FPRegs.size());
        bool KnownFPCallee = false;
        if (!CI.IsIndirect && !IsRelocExtern &&
            (!IsDirectImport || LocalFPStub) && CalleeFPArity) {
          auto AIt = CalleeFPArity->find(FPEntry);
          if (AIt != CalleeFPArity->end()) {
            FPLimit = std::min(FPLimit, AIt->second);
            KnownFPCallee = true;
          }
        }
        // A call through a function-pointer variable passes no more vector
        // arguments than the routine the variable starts at takes
        // (UseVariableArity), unless that routine is variadic and its arity
        // open.  Only the count carries over: a vector register the caller
        // leaves unset is still no argument, as for any indirect call.
        // gawk's `make_number`, which starts at a routine taking one double,
        // passed the vector registers after XMM0 too, unknown on the ways
        // where an earlier call had left them.
        // Behind them a call that may reach another routine passes a scalar
        // every way to it sets.
        std::optional<int> FirstRoutineFloats;
        if (CI.IsIndirect && UseVariableArity && !OpenVariadicArity &&
            CalleeFPArity)
          if (auto AIt = CalleeFPArity->find(VariableEntry);
              AIt != CalleeFPArity->end()) {
            if (MayCallAnother)
              FirstRoutineFloats = AIt->second;
            else
              FPLimit = std::min(FPLimit, AIt->second);
          }
        // A variadic callee that saves the vector registers (System V) reads
        // as many as the call's AL counts.  Past them a register holds what
        // earlier code left there, which the call passes on no more than
        // HighIR's scan takes it (an unknown count bounds nothing).  A C
        // library's variadic routine is one, as its tables or prototype say:
        // gawk's `xor eax, eax` before `sscanf` passes no vector, whatever an
        // earlier conversion left in XMM0.
        // A PLT stub borrows the local definition's variadic layout. It is
        // the definition that saves the vectors. Keep the stub as the target.
        const va_t VectorCountEntry =
            OpenVariadicArity ? VariadicEntry : FPEntry;
        if (!CI.IsIndirect && Op.VariadicVectorCount >= 0 &&
            ((VectorArgumentCallees &&
              VectorArgumentCallees->count(VectorCountEntry)) ||
             (Img && importIsVariadic(*Img, CI.TargetAddr))))
          FPLimit = std::min<int>(FPLimit, Op.VariadicVectorCount);
        // Width and count of FP arguments a pure tail-call forwarder passes
        // straight through.  External libc callees are NOT in CalleeFPArity
        // (that map is intra-module only), so consult the libc signature
        // directly: it both bounds the probe (FPLimit) and marks the callee
        // known so the live-in recovery below can fire for `cmag -> cabs`.
        uint16_t FwdFPArgSize = 8;
        if (UseExternalArity) {
          const libc::LibCArity &Sig = *ExternalArity;
          if (Sig.FpIsFloat)
            FwdFPArgSize = 4;
          if (!KnownFPCallee) {
            FPLimit = std::min(FPLimit, Sig.FpArgs);
            KnownFPCallee = true;
          }
        }
        auto fpValueLeftByCall = [&](const MedOp &Previous, uint64_t Reg) {
          uint16_t Bytes = 0;
          for (const auto &Clobber : Func.CallClobbers)
            if (Previous.CallSiteId &&
                Clobber.CallSiteId == Previous.CallSiteId &&
                Clobber.Value.Kind == MedVar::Reg &&
                Clobber.Value.RegOff == Reg)
              Bytes = std::max(Bytes, Clobber.Value.Size);
          if (!Bytes)
            Bytes = TRI.FPABIRegWidth ? TRI.FPABIRegWidth : FwdFPArgSize;
          return valueLeftByCall(Func, Previous, Reg, Bytes, TRI, Fmt);
        };
        const uint16_t FPViewBytes =
            TRI.FPABIRegWidth ? TRI.FPABIRegWidth : FwdFPArgSize;
        const auto fpPhiValue = [&](const MedBlock &Block,
                                    uint64_t Reg) -> std::optional<MedVar> {
          std::optional<MedVar> Value;
          for (const auto &Phi : Block.Phis)
            if (Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == Reg &&
                (!Value || (KnownFPCallee && Phi.Output.Size > Value->Size)))
              Value = Phi.Output;
          // Scalar writes update the complete architectural register. Narrow
          // read views are materialized on demand and can still carry an
          // older value at this join. PHI storage order is not write order.
          // Only a fixed contract supplies the consumed scalar lane. Unknown
          // argument discovery must not widen that lane into undefined bits.
          return Value;
        };
        // FP setup can dominate several branches that rejoin before the
        // call. With no local PHI, every predecessor must reach the same SSA
        // definition. A different write, clobber or uninitialized entry keeps
        // the argument unknown; finding one path's definition is not enough.
        auto reachingFPArgCrossBlock =
            [&](uint64_t Reg) -> std::optional<MedVar> {
          if (!KnownFPCallee || !Blk.ExceptionalPreds.empty() ||
              Func.ModuleAnalysisRoots.contains(Blk.StartAddr))
            return std::nullopt;
          llvm::DenseSet<int> Seen;
          llvm::SmallVector<int, 8> Work(Blk.Preds.begin(), Blk.Preds.end());
          std::optional<MedVar> Common;
          while (!Work.empty()) {
            const int Id = Work.pop_back_val();
            if (!Seen.insert(Id).second)
              continue;
            const MedBlock *B = BlockIds.last(Id);
            if (!B)
              return std::nullopt;
            std::optional<MedVar> Value;
            for (int J = static_cast<int>(B->Ops.size()) - 1; J >= 0; --J) {
              const auto &Prev = B->Ops[J];
              if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size > 0 &&
                  Prev.Output.RegOff == Reg) {
                Value = Prev.Output;
                break;
              }
              if (callClobbersRegister(Prev, Reg, FPViewBytes, TRI, Fmt)) {
                Value = fpValueLeftByCall(Prev, Reg);
                if (!Value)
                  return std::nullopt;
                break;
              }
            }
            if (!Value)
              Value = fpPhiValue(*B, Reg);
            if (Value) {
              if (Common && (*Common != *Value || Common->Size != Value->Size))
                return std::nullopt;
              Common = *Value;
              continue;
            }
            if (B->Preds.empty() || !B->ExceptionalPreds.empty() ||
                B == &Func.Blocks.front() ||
                Func.ModuleAnalysisRoots.contains(B->StartAddr))
              return std::nullopt;
            Work.append(B->Preds.begin(), B->Preds.end());
          }
          return Common;
        };
        for (int K = 0; K < FPLimit; ++K) {
          uint64_t Reg = FPRegs[K];
          int Position = K;
          bool PartialInteger = false;
          uint16_t VectorSetup = 0;
          if (PositionalFP) {
            const auto Slot = llvm::find(FPParamRegs, Reg);
            if (Slot == FPParamRegs.end())
              continue;
            Position = static_cast<int>(Slot - FPParamRegs.begin());
            if (Position >= static_cast<int>(IntParamRegs.size()) ||
                Position >= MaxArgs)
              continue;
            if (FoundMask[Position]) {
              const bool SpeculativeIncoming =
                  Found[Position].Kind == MedVar::Param &&
                  PromoteParams.count(Found[Position].RegOff) &&
                  !PromotedBefore.count(Found[Position].RegOff) &&
                  llvm::none_of(Func.Params, [&](const MedVar &P) {
                    return P.RegOff == Found[Position].RegOff;
                  });
              if ((SummarizedIntegerOperands || BoundPositions) &&
                  Position < Op.CalleeRegisterArgs)
                continue;
              if (!SpeculativeIncoming &&
                  !callLeftovers().containsForRegister(
                      Found[Position], IntParamRegs[Position])) {
                // A GPR left clobbered on one edge cannot claim a shared
                // position ahead of a scalar supplied on every edge.
                if (!UntypedWin64Callback)
                  continue;
                VectorSetup = Op.indirectVectorBytes(Position);
                PartialInteger = !VectorSetup && !SetInBlock[Position] &&
                                 PartialCallbackRegister(
                                     Found[Position], IntParamRegs[Position]);
                if (!VectorSetup && !PartialInteger)
                  continue;
              }
            }
          }
          std::optional<MedVar> V;
          va_t ReachingWriteAddr = 0;
          const MedOp *Clobber = nullptr;
          for (int J = static_cast<int>(OI) - 1; J >= 0; --J) {
            auto &Prev = Blk.Ops[J];
            if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size > 0 &&
                Prev.Output.RegOff == Reg) {
              if (!V) {
                V = Prev.Output;
                ReachingWriteAddr = Prev.Addr;
              } else if (ReachingWriteAddr != 0 &&
                         Prev.Addr == ReachingWriteAddr) {
                if (Prev.Output.Size > V->Size)
                  V = Prev.Output;
              } else {
                break;
              }
            }
            // SSE/intrinsic ops that pack a floating-point argument into an XMM
            // register (unpcklps / shufps / cvt*) are modeled as INTRINSIC, so
            // an FP argument set up through them sits *before* the INTRINSIC
            // that writes a later argument register — do not stop the scan
            // there. Only a real call clobbers the caller-saved XMM bank and
            // bounds it.
            if (Prev.Opcode == NdOp::CALL || Prev.Opcode == NdOp::INDIR_CALL) {
              if (V)
                break;
              if (callClobbersRegister(Prev, Reg, FPViewBytes, TRI, Fmt)) {
                Clobber = &Prev;
                break;
              }
            }
          }
          if (!V && Clobber && KnownFPCallee)
            V = fpValueLeftByCall(*Clobber, Reg);
          if (!V && !Clobber) {
            V = fpPhiValue(Blk, Reg);
            // A join of caller-saved clobbers supplies no argument setup.
            // A known FP contract still observes the unavailable value;
            // mixed joins and partially preserved lanes remain inputs here,
            // where the check below may still end the list.
            if (V && !KnownFPCallee && callLeftovers().contains(*V))
              V.reset();
            // A call into Go code takes no join of an entry value where no
            // parameter arrives either (setOnEveryWay).
            if (V && GoRegisterCall &&
                !setOnEveryWay(Func, *V, callLeftovers(), DefSites))
              V.reset();
          }
          if (!V && !Clobber)
            V = reachingFPArgCrossBlock(Reg);
          if (V && FirstRoutineFloats && K >= *FirstRoutineFloats &&
              (!isScalarValue(*V, DefSites) ||
               !setOnEveryWay(Func, *V, callLeftovers(), DefSites)))
            V.reset();
          // A real outgoing stack word establishes every preceding position.
          // A declared but otherwise unread scalar can reach its own position
          // untouched. A write, a clobber or a join invalidates that proof.
          if (!V && !Clobber && !KnownFPCallee && Win64Stack && PositionalFP &&
              UnboundIndirect && OpenStackWords && HasStackArg &&
              Op.NumInputs == 1 && !Op.ScalarCallSignature &&
              !Op.IntegerCallSignature &&
              size_t(Position) < Func.Params.size()) {
            const MedVar &P = Func.Params[Position];
            if (P.Kind == MedVar::Param && P.Id == -1 && P.RegOff == Reg &&
                (P.Size == sizeof(float) || P.Size == sizeof(double))) {
              const auto Lane = Func.FPParamScalarBytes.find(Reg);
              if (Lane != Func.FPParamScalarBytes.end() &&
                  Lane->second == P.Size && incomingFPArgument(Blk, OI, Reg)) {
                V = P;
                HasPositionalScalar = true;
              }
            }
          }
          if (!V && !Clobber && KnownFPCallee &&
              incomingFPArgument(Blk, OI, Reg)) {
            // The callee's scalar lane width is independent of its return
            // width. Keep that evidence when promoting a forwarded input.
            uint16_t ScalarBytes = 0;
            if (!CI.IsIndirect && !IsRelocExtern && CalleeFPScalarBytes)
              if (auto It = CalleeFPScalarBytes->find(FPEntry);
                  It != CalleeFPScalarBytes->end())
                if (auto Lane = It->second.find(Reg); Lane != It->second.end())
                  ScalarBytes = Lane->second;
            MedVar LiveIn;
            LiveIn.Kind = MedVar::Param;
            LiveIn.RegOff = Reg;
            LiveIn.SSAVer = 0;
            LiveIn.Size = ScalarBytes ? ScalarBytes : FwdFPArgSize;
            LiveIn.TheArch = TheArch;
            V = LiveIn;
            auto &Promoted = PromoteFPParams[Position];
            if (Promoted.Size < LiveIn.Size)
              Promoted = LiveIn;
            if (ScalarBytes) {
              // Different paths can consume different low scalar lanes.
              // Retain every byte either path reads, independently of block
              // traversal order; each call keeps its own narrower read.
              auto &Width = Func.FPParamScalarBytes[Reg];
              Width = std::max(Width, ScalarBytes);
            }
          }
          // A fixed callee consumes every parameter in its proven prefix.
          // An unproved reaching value does not shorten that signature or
          // turn a later FP register into an earlier argument. Keep it
          // explicitly unavailable, as integer argument recovery does.
          if (!V && KnownFPCallee && !PositionalFP && !OpenVariadicArity &&
              !(VectorArgumentCallees && VectorArgumentCallees->count(FPEntry)))
            V = MedVar::makeUnspecified(FPViewBytes, TheArch);
          if (!V) {
            if (PositionalFP)
              continue;
            break; // Independent FP banks use a consecutive prefix.
          }
          // Nor does a direct callee nothing describes read a floating
          // register each way leaves holding only such a leftover or what no
          // parameter brought in.
          if (!KnownFPCallee && Op.NumInputs == 1 && !Op.SourceCallHint &&
              !(VectorArgumentCallees &&
                VectorArgumentCallees->count(FPEntry)) &&
              (callLeftovers().containsForRegister(*V, Reg) ||
               (TheArch == Arch::ARM && Op.CalleeVectorArgs <= 0 &&
                PartialCallbackRegister(*V, Reg)) ||
               (!CI.IsIndirect && TheArch == Arch::X64 &&
                Fmt == BinaryFormat::ELF && leftOnlyGarbage(*V, Reg)))) {
            if (PositionalFP)
              continue;
            break;
          }
          if (PositionalFP) {
            // The GPR may have held the address of this scalar. A whole
            // vector copy still needs evidence of the actual low lane.
            if (VectorSetup &&
                (V->Kind != MedVar::Reg || V->RegOff != Reg ||
                 V->Size != TRI.FPABIRegWidth ||
                 !localScalarWidth(*V, Blk, DefSites, VectorSetup)))
              continue;
            if (PartialInteger) {
              // A scalar load can zero-extend into a temporary before a
              // full-width copy to the argument register. A vector copy
              // alone says nothing about the low lane.
              MedVar Scalar = *V;
              const auto Site = DefSites.find(Scalar);
              if (!Site.Ambiguous && Site.Op && Site.Op->Opcode == NdOp::COPY &&
                  Site.Op->NumInputs == 1 &&
                  Site.Op->Inputs[0].Kind == MedVar::Temp &&
                  Site.Op->Inputs[0].Size == Scalar.Size)
                Scalar = Site.Op->Inputs[0];
              if (!isScalarValue(Scalar, DefSites) ||
                  !setOnEveryWay(Func, Scalar, callLeftovers(), DefSites))
                continue;
            }
            if (FoundMask[Position] && Found[Position].Kind == MedVar::Param &&
                !PromotedBefore.count(Found[Position].RegOff))
              PromoteParams.erase(Found[Position].RegOff);
            HasPositionalScalar |=
                UntypedWin64Callback && V->Kind == MedVar::Reg;
            Found[Position] = *V;
            FoundMask[Position] = true;
            FromStackScan[Position] = false;
          } else {
            FoundFP.push_back(*V);
          }
        }
      }

      // Append FP/vector overflow stack arguments (the 9th+ floating-point
      // value, spilled past v0-v7 / xmm0-7) as scalar FP arguments in offset
      // order, so the emitter places them on the stack exactly as the callee
      // reads them (two AAPCS64-packed floats per 8-byte slot, doubles one per
      // slot, and a float alone in its slot elsewhere).  Only when the FP
      // argument registers are full (overflow is possible) and the run is
      // contiguous from the call SP -- a higher store is a local spill, and an
      // integer stack argument at offset 0 (mixed int+FP overflow) leaves the
      // run empty, falling back to the 8-byte-slot model below.  The covered
      // slots are cleared so that model does not also emit them.
      // The stack offset of each value the overflow run appends to FoundFP.
      std::vector<int64_t> FPOverflowOffsets;
      if (!PositionalFP && CI.IsIndirect && !FPStackByOff.empty() &&
          !FPParamRegs.empty() &&
          static_cast<int>(FoundFP.size()) ==
              static_cast<int>(FPParamRegs.size())) {
        const int NumRegArgSlots = static_cast<int>(IntParamRegs.size());
        const int SlotSize = TRI.PointerSize;
        int64_t Next = 0;
        for (auto &Entry : FPStackByOff) {
          // The rest of a slot a narrower value leaves empty is no gap.
          if (Entry.first != Next &&
              (SlotSize <= 0 ||
               Entry.first !=
                   static_cast<int64_t>(llvm::alignTo(Next, SlotSize))))
            break; // gap ends the contiguous overflow run
          FoundFP.push_back(Entry.second);
          FPOverflowOffsets.push_back(Entry.first - CallLayout.CallStackBase);
          if (SlotSize > 0) {
            int Slot =
                NumRegArgSlots + static_cast<int>(Entry.first / SlotSize);
            if (Slot >= 0 && Slot < MaxArgs) {
              FoundMask[Slot] = false;
              Found[Slot] = MedVar();
              FromStackScan[Slot] = false;
            }
          }
          Next = Entry.first +
                 (Entry.second.Size > 0 ? Entry.second.Size : SlotSize);
        }
      }

      // A variable this image's routine starts at passes no more than that
      // routine takes, unless another may be there: then the stack arguments
      // the call stores behind its registers follow.
      if (UseVariableArity && MayCallAnother)
        while (CalleeArgs < MaxArgs && FoundMask[CalleeArgs] &&
               FromStackScan[CalleeArgs])
          ++CalleeArgs;
      if (UseVariableArity)
        for (int K = std::max(0, CalleeArgs); K < MaxArgs; ++K) {
          FoundMask[K] = false;
          Found[K] = MedVar();
          FromStackScan[K] = false;
        }
      // Bound a direct call to a known non-variadic libc function to its true
      // arity.  The heuristic register/FP/stack scans over-collect arguments
      // for an external callee whose signature is unknown -- a dead incoming
      // parameter still resident in its register, a SIMD scratch register (a
      // string-init q-register picked up by the FP scan), or a spill near the
      // call -- and the emitter then declares the external callee variadic and
      // places those bogus overflow arguments on the stack (Darwin AArch64),
      // corrupting the caller frame.  A known libc arity drops the surplus
      // exactly.  (Variadic libc callees are handled by DarwinVarArgBase
      // above.) Gated to an import, relocation-named external, or call whose
      // arity is otherwise unknown, so an intra-module function that happens
      // to share a registered name keeps its recovered signature.
      if (UseExternalArity && !HeaderVariadic) {
        const int Integers = ExternalArity->IntArgs + CoreFPWords;
        for (int K = std::max(0, Integers); K < MaxArgs; ++K) {
          FoundMask[K] = false;
          Found[K] = MedVar();
          FromStackScan[K] = false;
        }
        // A MEMORY-class record follows every register position on the stack
        // without reading the registers between its scalar prefix and that
        // stack run. Their flat operand positions are padding, not arguments.
        // Where stack arguments follow the used registers (i386), those
        // positions already hold stack arguments and must be retained.
        if (PrototypeArguments)
          for (int K = std::max(0, CalleeRegArgs);
               K < StackArgBase && K < MaxArgs; ++K) {
            FoundMask[K] = false;
            Found[K] = MedVar();
            FromStackScan[K] = false;
          }
        const int Floats = CoreRegisterFloats ? 0 : ExternalArity->FpArgs;
        if (static_cast<int>(FoundFP.size()) > Floats)
          FoundFP.resize(std::max(0, Floats));
      }

      // --- Assemble the argument list in callee parameter order ---
      // The callee parameter list is integer-register, then FP/vector (a
      // separate register class), then stack (the detectRegisterParams /
      // detectXMMParams / detectStackParams order), so the recovered arguments
      // follow suit.  When the callee takes floating-point arguments its
      // integer arity is fully determined (detectXMMParams has run), so cap the
      // integer arguments to it — otherwise a value merely live in a parameter
      // register (the caller's own incoming argument) would be handed to an
      // FP-only callee ahead of its FP arguments, misaligning them.  A
      // pure-integer callee without bound operands is left uncapped: a
      // forwarder's parameters are promoted only during its own ABI
      // recovery, so its arity is not yet known here.
      const int NumIntRegArgs = static_cast<int>(IntParamRegs.size());
      // An unknown callee reads, beside the registers its setup writes, only
      // those the setup leaves below the highest one it writes and does not
      // read again (see readForwardedArguments). A register the setup reads
      // again for a load or for the target proves no argument below it.
      // An incoming register above that is none of the
      // call's, and taking it would give this function a parameter its
      // summary does not read, which its callers cannot pass.
      if (CI.IsIndirect && !IsIndirectImport && !VariableCallee &&
          CalleeRegArgs < 0 && !ExternalArity && !HeaderVariadic &&
          !PrototypeArguments && Op.CalleeRegisterArgs < 0 && IntRegArgsApply) {
        size_t Begin = 0;
        for (size_t J = OI; J-- > 0;)
          if (endsCallArgumentSetup(Blk.Ops[J], /*RegistersOnly=*/true)) {
            Begin = J + 1;
            break;
          }
        // The values each written register holds: its own, and the
        // temporary it is a copy of, which copy propagation leaves the later
        // reads naming (`mov rdx, [rdi]; call [rdx+8]` reads the load).
        using HeldValue = std::tuple<int, int, int>;
        const auto Identity = [](const MedVar &V) {
          return HeldValue{V.Kind, V.Id, V.SSAVer};
        };
        std::vector<bool> Written(MaxArgs), ReadAgain(MaxArgs);
        std::vector<std::vector<HeldValue>> Holds(MaxArgs);
        for (size_t J = Begin; J <= OI; ++J) {
          const MedOp &Setup = Blk.Ops[J];
          for (uint8_t I = 0; I < Setup.NumInputs; ++I) {
            const MedVar &In = Setup.Inputs[I];
            if (In.Kind != MedVar::Reg && In.Kind != MedVar::Temp)
              continue;
            for (int K = 0; K < MaxArgs; ++K)
              if (Written[K] && llvm::is_contained(Holds[K], Identity(In)))
                ReadAgain[K] = true;
          }
          if (J == OI)
            break;
          if (Setup.Output.Kind == MedVar::Reg && Setup.Output.Size)
            if (const int K = regToIntArgIdx(Setup.Output.RegOff);
                K >= 0 && K < MaxArgs) {
              Written[K] = true;
              ReadAgain[K] = false;
              Holds[K] = {Identity(Setup.Output)};
              if (Setup.Opcode == NdOp::COPY && Setup.NumInputs == 1 &&
                  Setup.Inputs[0].Kind == MedVar::Temp)
                Holds[K].push_back(Identity(Setup.Inputs[0]));
            }
        }
        int Highest = -1;
        for (int K = 0; K < MaxArgs; ++K)
          if (Written[K] && !ReadAgain[K])
            Highest = K;
        // Match readForwardedArguments only if that same positional
        // scalar survived SSA and has a unique definition in this block.
        if (LastScalarSlot > Highest && FoundMask[LastScalarSlot] &&
            !FromStackScan[LastScalarSlot]) {
          const auto &V = Found[LastScalarSlot];
          if (V.Kind == MedVar::Reg &&
              V.RegOff == FPParamRegs[LastScalarSlot] &&
              V.Size == TRI.FPABIRegWidth &&
              localScalarWidth(V, Blk, DefSites,
                               Op.indirectVectorBytes(LastScalarSlot)))
            Highest = LastScalarSlot;
        }
        // Only a register this call alone would make a parameter goes: one
        // the function reads anyway, or an earlier call promoted, stays and
        // the call passes it, as it does any value a setup wrote.
        for (int K = Highest + 1; K < MaxArgs; ++K) {
          const MedVar &Value = Found[K];
          if (!FoundMask[K] || Value.Kind != MedVar::Param ||
              !PromoteParams.count(Value.RegOff) ||
              PromotedBefore.count(Value.RegOff))
            continue;
          if (StackForwards(K) && StackArgBase < MaxArgs &&
              FoundMask[StackArgBase] && FromStackScan[StackArgBase])
            continue;
          PromoteParams.erase(Value.RegOff);
          FoundMask[K] = false;
          Found[K] = MedVar();
        }
      }
      bool CalleeHasFP = false;
      if (!CheckedStackCall && !CI.IsIndirect && !IsRelocExtern &&
          CalleeFPArity) {
        auto FIt = CalleeFPArity->find(FPEntry);
        CalleeHasFP = FIt != CalleeFPArity->end() && FIt->second > 0;
      }
      // A complete pre-SSA read summary owns the register values. A later
      // recovered stack parameter can still require the unused positional
      // slots between that prefix and the stack. Keep those slots as padding;
      // setup scans cannot turn their scratch registers into arguments.
      const bool SummarizedRegisterPadding =
          PrototypeRegisterPadding ||
          (PositionalSlots && NoVectorArguments && !CalleeHasFP &&
           !CI.IsIndirect && !CI.ArgumentsInCalleeRegisterOrder &&
           !HeaderVariadic && !OpenVariadicArity && CalleeArgs > NumIntRegArgs);
      // A variadic callee that takes its vector argument registers (System
      // V) takes every integer one before them, past its named ones too.
      const bool EveryIntegerPosition = !CI.IsIndirect &&
                                        VectorArgumentCallees &&
                                        VectorArgumentCallees->count(FPEntry);
      int IntCap = SummarizedRegisterPadding   ? NumIntRegArgs
                   : SummarizedIntegerOperands ? Op.CalleeRegisterArgs
                   : (!PositionalFP && CalleeHasFP && CalleeRegArgs >= 0 &&
                      !EveryIntegerPosition)
                       ? CalleeRegArgs
                       : NumIntRegArgs;

      // Where 64-bit arguments are pair-aligned (ARM AAPCS: an even-odd
      // register pair, an 8-byte aligned stack slot), argument lanes are not
      // contiguous: the callee models every 4-byte lane as a parameter but
      // never reads the wasted / padding lanes.  Fill those interior gaps with
      // zero up to the callee's known arity instead of truncating the argument
      // list at the first gap, so the per-lane layout matches the callee on
      // both sides.
      //
      // A policy can also take an empty first stack slot below a stored later
      // one as an argument the compiler did not store (MedABIPassI386.cpp);
      // only exactly that shape fills gaps there, so ordinary calls keep the
      // strict first-gap cutoff and their register/stack lane classification.
      bool LeadingGap = false;
      if (!CheckedStackCall && !RegistrationObjectCall && Policy &&
          Policy->LeadingStackGapIsUnusedArgument && !CI.IsIndirect &&
          CalleeArgs >= 0 && MaxArgs > 0 && !FoundMask[0])
        for (int K = 1; K < MaxArgs; ++K)
          if (FoundMask[K]) {
            LeadingGap = true;
            break;
          }
      const bool FillGaps =
          ((Convention && Convention->PairAlignedWideArguments) ||
           LeadingGap) &&
          !CI.IsIndirect && CalleeArgs >= 0;
      if (NeedsStackBoundary) {
        // Restore the owner's actual values after local packing/forwarding.
        // Even a complete proof cannot certify a different value solely
        // because it happens to occupy the same slot. An incomplete proof
        // additionally refuses all required carriers it did not establish.
        for (int K = StackArgBase; K < std::min(CalleeArgs, MaxArgs); ++K) {
          const int64_t Offset = CallLayout.CallStackBase +
                                 (K - StackArgBase) * CallLayout.SlotBytes;
          const auto Wide = WideStackSlots.find(Offset);
          if (Wide != WideStackSlots.end() &&
              !UndefinedScratchSlot(Wide->second.StoredValue)) {
            Found[K] = ExtractStackLane(
                Wide->second.StoredValue, Wide->second.MemoryOffset,
                CallLayout.SlotBytes, CallLayout.SlotBytes);
            FoundMask[K] = FromStackScan[K] = true;
            continue;
          }
          if (const auto Join = StackJoins.Slots.find(Offset);
              Join != StackJoins.Slots.end() && JoinedValues[Join->second]) {
            Found[K] = *JoinedValues[Join->second];
            FoundMask[K] = FromStackScan[K] = true;
            continue;
          }
          const auto Reaching = ReachingStackStores.find(Offset);
          const bool Proven = Reaching != ReachingStackStores.end() &&
                              Reaching->second.Size == CallLayout.SlotBytes &&
                              !UndefinedScratchSlot(Reaching->second);
          if (Proven || StackSetupIncomplete) {
            Found[K] = Proven ? Reaching->second : MedVar{};
            FoundMask[K] = FromStackScan[K] = Proven;
          }
        }
      }
      // The emitters expect the integer bank first, then the logical FP
      // arguments. Never fill a missing half with alignment padding.
      if (CoreRegisterFloats && !Op.ExactArguments &&
          (!ExternalArity->FpIsFloat || ExternalArity->FpFirst)) {
        const auto Word = IntegerLayout.SlotBytes;
        auto ReadWord = [&](int Index) -> MedVar {
          if (Index >= MaxArgs || !FoundMask[Index] ||
              Found[Index].Size != Word ||
              FromStackScan[Index] != (Index >= NumIntParamRegs))
            return MedVar::makeUnspecified(Word, TheArch);
          return Found[Index];
        };
        for (int I = 0; I < ExternalArity->IntArgs; ++I)
          CI.Args.push_back(ReadWord(CoreFPWords + I));
        for (int I = 0; I < CoreFPWords;) {
          const MedVar Low = ReadWord(I++);
          if (ExternalArity->FpIsFloat) {
            CI.Args.push_back(Low);
            continue;
          }
          const MedVar High = ReadWord(I++);
          if (Low.Kind == MedVar::Unspecified ||
              High.Kind == MedVar::Unspecified) {
            CI.Args.push_back(MedVar::makeUnspecified(sizeof(double), TheArch));
            continue;
          }
          MedOp Join;
          Join.Opcode = NdOp::CONCAT;
          Join.Addr = Op.Addr;
          Join.OriginSeq = Op.OriginSeq;
          Join.Output.Kind = MedVar::Temp;
          Join.Output.Id = FreshId++;
          Join.Output.SSAVer = 0;
          Join.Output.Size = sizeof(double);
          Join.Output.TheArch = TheArch;
          Join.addInput(High);
          Join.addInput(Low);
          CI.Args.push_back(Join.Output);
          CallLaneOps.push_back(std::move(Join));
        }
        RecordCall();
        continue;
      }

      // Assemble up to the highest recovered lane so interior gaps are filled
      // but no trailing argument is invented.  A reliable callee arity (>0; a
      // not-yet-promoted forwarder still reports 0 at this point) additionally
      // drops a stray lane recovered above the real argument list.
      int AssembleEnd = EFIWords                 ? *EFIWords
                        : CheckedStackCall       ? CalleeArgs
                        : RegistrationObjectCall ? CalleeArgs
                                                 : MaxArgs;
      if (FillGaps) {
        int LastFound = -1;
        for (int K = 0; K < MaxArgs; ++K)
          if (FoundMask[K])
            LastFound = K;
        AssembleEnd = LastFound + 1;
        // A known fixed stack argument remains required when a memory effect
        // or an incomplete proof prevents recovering its value. Pair-aligned
        // register padding does not authorize omitting the callee's trailing
        // stack inputs.
        if (StackSetupIncomplete && !HeaderVariadic && !OpenVariadicArity &&
            CalleeArgs > StackArgBase)
          AssembleEnd = std::max(AssembleEnd, std::min(CalleeArgs, MaxArgs));
        if (!HeaderVariadic && CalleeArgs > 0 && CalleeArgs < AssembleEnd)
          AssembleEnd = CalleeArgs;
      }
      std::vector<MedVar> IntPart, StackPart;
      // The register slot each of IntPart's arguments was found in.
      std::vector<int> IntPartSlots;
      // Each stack argument's offset from the first stack argument: the
      // slot the stack scan found it in.
      std::vector<int64_t> StackPartOffsets;
      const MedVar *CopiedStack = nullptr;
      bool Reloaded = false;
      if (RegparmStack && !HeaderVariadic && !OpenVariadicArity &&
          StackArgBase == CalleeRegArgs && !Op.IsTailCall &&
          CalleeArgs <= MaxArgs && CallLayout.CallStackBase == 0 &&
          CallLayout.SlotBytes == 4)
        CopiedStack =
            i386CopiedStack(Blk, OI, CalleeArgs - StackArgBase, Reloaded);
      for (int K = 0; K < AssembleEnd; ++K) {
        const bool SummarizedPadding = SummarizedRegisterPadding &&
                                       K >= Op.CalleeRegisterArgs &&
                                       K < StackArgBase;
        const bool Gap = !FoundMask[K] || SummarizedPadding;
        // An open bound does not prove a stack argument beyond an empty
        // word. Only an odd slot can be skipped to align a double word.
        // A later store past any other gap belongs to the caller's frame.
        if (BaseVariadic && Gap && K >= StackArgBase &&
            (K - StackArgBase) % 2 == 0)
          break;
        // A register position the callee does not read ends nothing where its
        // known arity continues on the stack: a callee with no integer register
        // argument (a long double, a record passed in memory, a tenth double)
        // still takes the slots its caller stored.
        const bool UnreadRegisterPosition =
            SummarizedPadding ||
            (((UseExternalArity && PrototypeArguments) ||
              (!CI.IsIndirect && !PositionalSlots && !HeaderVariadic &&
               !OpenVariadicArity)) &&
             CalleeRegArgs >= 0 && K >= CalleeRegArgs && K < StackArgBase &&
             CalleeArgs > StackArgBase);
        // A known fixed signature can consume a later stack slot even when
        // no store defines an interior slot. Keep that missing machine value
        // explicit; truncating here would also discard every later argument.
        const bool RequiredStackPosition = !HeaderVariadic &&
                                           !OpenVariadicArity &&
                                           K >= StackArgBase && K < CalleeArgs;
        if (Gap && !FillGaps && !UnreadRegisterPosition &&
            !RequiredStackPosition) {
          // Indirect integer variadic (Darwin): stack arguments live in high
          // slots while the register prefix has interior gaps.  Pure-FP
          // indirect calls route overflow through FoundFP instead; do not skip
          // gaps there or spurious integer stack slots get assembled and
          // corrupt the arg list (ind-fp-stackarg regression).  Also do not
          // skip gaps once the call has been resolved to a known variadic
          // callee (DarwinVarArgBase
          // >= 0): its varargs are a CONTIGUOUS run from the fixed prefix, so
          // the first gap ends the run -- skipping past it would re-collect the
          // caller's own local function-pointer stores (at higher frame
          // offsets) as spurious trailing varargs and shift the callee's reads.
          // Only a register gap: stack arguments are contiguous, and a slot
          // past a stack gap holds whatever an earlier push left there (an
          // i386 get-PC call's return address).
          // Win64 reserves all four positions, including an unproven one.
          // A stacked word cannot slide into that gap.
          if (CI.IsIndirect &&
              !(Win64Stack && PositionalSlots && OpenStackWords) &&
              FoundFP.empty() && !IndirectSretSetup && DarwinVarArgBase < 0 &&
              K < StackArgBase) {
            bool Higher = false;
            for (int H = K + 1; H < AssembleEnd; ++H)
              if (FoundMask[H] && FromStackScan[H]) {
                Higher = true;
                break;
              }
            if (Higher)
              continue;
          }
          break;
        }
        MedVar A =
            !Gap ? Found[K]
            : RequiredStackPosition && (!FillGaps || StackSetupIncomplete)
                ? MedVar::makeUnspecified(CallLayout.SlotBytes, TheArch)
                : MedVar::makeConst(0, CallLayout.SlotBytes);
        if (CopiedStack && Reloaded && RequiredStackPosition) {
          A = Blk.Ops[OI - 2 * (CalleeArgs - K) + 1].Output;
        } else if (CopiedStack && RequiredStackPosition) {
          // Read the actual outgoing word after REP, not the source before
          // it. Inserting the load here preserves overlap and fault order.
          MedOp Address;
          Address.Opcode = NdOp::INT_ADD;
          Address.Addr = Op.Addr;
          Address.Output.Kind = MedVar::Temp;
          Address.Output.Id = FreshId++;
          Address.Output.TheArch = TheArch;
          Address.Output.Size = 4;
          Address.addInput(*CopiedStack);
          Address.addInput(MedVar::makeConst(
              4 * (K - StackArgBase), 4, ConstantAddressProvenance::Scalar));
          MedOp Load;
          Load.Opcode = NdOp::LOAD;
          Load.Addr = Op.Addr;
          Load.Output = Address.Output;
          Load.Output.Id = FreshId++;
          Load.addInput(Address.Output);
          A = Load.Output;
          CallLaneOps.push_back(std::move(Address));
          CallLaneOps.push_back(std::move(Load));
        }
        if (A.Kind == MedVar::Unspecified && RequiredStackPosition &&
            RecoverStackJoins && Win64Stack && !CheckedStackCall &&
            !RegistrationObjectCall)
          Win64CallStackInput::bind(A, Img, Op.Addr, CI.TargetAddr,
                                    CallLayout.CallStackBase +
                                        (K - StackArgBase) *
                                            CallLayout.SlotBytes,
                                    LastStackInputVersion);
        // A slot found by the stack scan is a stack argument even when its
        // index falls in the integer-register range (i386 FP-register callee
        // with no integer register argument); assemble it after the FP
        // arguments. Classify a gap by the call's register/stack boundary,
        // which can precede the end of the register bank on i386.
        if (K < NumIntRegArgs && (Gap ? K < StackArgBase : !FromStackScan[K])) {
          if (K < IntCap) {
            IntPart.push_back(A);
            IntPartSlots.push_back(K);
          }
        } else if (!NoStackParameters) {
          StackPart.push_back(A);
          StackPartOffsets.push_back(static_cast<int64_t>(K - StackArgBase) *
                                     IntegerLayout.SlotBytes);
        }
        // A wide stack argument (an 8-byte double passed whole) covers several
        // argument slots.  A direct call records the ones such a value fills
        // (WholeValues) and splits any other wide store into per-slot lanes,
        // so a "wide" found arg of its that is not recorded is followed by
        // genuine separate-argument slots that must NOT be skipped.  For an
        // INDIRECT call the callee arity is unknown, so SplitWide above leaves
        // the wide store unsplit and its high slot a gap that would otherwise
        // truncate the rest of the argument list -- skip the slots it
        // occupies.
        // Register values occupy one register position. n32's pointers are
        // four bytes, but its integer registers and stack slots are eight.
        if (const auto Wide = WholeValues.find(K);
            Wide != WholeValues.end() && !Gap)
          K += Wide->second - 1;
        if (!Gap && CI.IsIndirect && FromStackScan[K] &&
            Found[K].Size > CallLayout.SlotBytes && CallLayout.SlotBytes > 0) {
          int Span = Found[K].Size / CallLayout.SlotBytes;
          if (Span > 1)
            K += Span - 1;
        }
      }
      // A register that holds, on every path to the call, only what earlier
      // calls left in it was set for no argument of this one.  Past the
      // register arguments the callee is known to take -- the named ones of
      // a variadic callee, whose save area spills the rest
      // (callRegisterArity), or none where nothing says what it takes -- the
      // first such register ends the call's register arguments; where stack
      // arguments follow, which keep their places, each such register passes
      // zero.  Passed on, it would be an unknown value, which HighC traps on
      // before the call where the program passed what the callee never reads.
      // Below that the callee reads the register, and its unknown value stays.
      if (IntRegArgsApply && !CheckedStackCall && !RegistrationObjectCall) {
        int Known = 0;
        if (!CI.IsIndirect || UseExternalArity || UseVariableArity)
          Known = std::max(CalleeRegArgs, ReadPrefix);
        if (CI.IsIndirect)
          Known = std::max<int>(Known, Op.CalleeRegisterArgs);
        // Only a verified spill and reload distinguishes a trailing entry
        // copy from an untouched forwarded word. A later write or stack
        // argument still establishes the entire preceding prefix.
        if (UntypedWin64Callback && EntryCopies.any() && StackPart.empty() &&
            !IsTailJump && !Op.IsTailCall && !Func.ForwardsArguments &&
            !Op.ExactArguments && !Op.Inputs[0].isConst() && HaveCallSpDelta &&
            (HasPositionalScalar ||
             (!IntPartSlots.empty() && IntPartSlots.front() == 0 &&
              SetInBlock.front() && !EntryCopies[0])) &&
            reloadsWin64EntryWords(Ctx, CallSpDelta)) {
          while (!IntPart.empty()) {
            const int Slot = IntPartSlots.back();
            const auto &V = IntPart.back();
            if (Slot < Known || Slot < HandedOnRegisters ||
                !EntryCopies[Slot] || V.Kind != MedVar::Reg ||
                V.RegOff != IntParamRegs[Slot] || V.SSAVer != 0)
              break;
            IntPart.pop_back();
            IntPartSlots.pop_back();
          }
        }
        // An amd64 kernel logger spills the entire anonymous register
        // bank, even for a runtime format consuming no words. Only the
        // named prefix is mandatory. A kill on *every* path cannot be
        // an anonymous operand; retain mixed PHIs and literal contracts.
        const bool DynamicLogger =
            Logger && TheArch == Arch::X64 && SummarizedIntegerOperands &&
            !CI.ArgumentsInCalleeRegisterOrder && !Op.IntegerCallSignature &&
            !Op.CalleeVectorSlots && Op.CalleeVectorArgs <= 0 &&
            Op.CalleeStackArgs <= 0 && FoundFP.empty() &&
            Known > Logger->FixedCount && Op.NumInputs == 1u + Known &&
            IntPart.size() == static_cast<size_t>(Known) &&
            !constantsHeld(IntPart[Logger->formatIndex()], DefSites);

        if (DynamicLogger && Op.DoesNotReturn && Known == 6 &&
            Logger->FixedCount == 1 && HaveCallSpDelta && !Func.SkippedSSA &&
            Func.CompleteLiftCoverage && x86LinuxLogger(Img, Func.Entry) &&
            forwardsLinuxVaList(StackPart, StackPartOffsets, IntPart[1],
                                CallSpDelta, StackDeltas)) {
          StackPart.clear();
          StackPartOffsets.clear();
        }
        const bool LoggerBank = DynamicLogger && StackPart.empty();
        if (LoggerBank) {
          Known = Logger->FixedCount;
          std::optional<unsigned> Count;
          if (Logger->FixedCount == 2) {
            const auto Target = Img->statedFunctionNameAt(CI.TargetAddr);
            if (Target == "trace_seq_printf" && IntPartSlots.size() >= 4 &&
                IntPartSlots[2] == 2 && IntPartSlots[3] == 3)
              Count = bindTraceString(*Img, Func, Blk, Op, IntPart, BlockIds,
                                      StackDeltas);
            else if (Target == "audit_log_format")
              Count = stackedLogArity(*Img, *Logger, Func, Blk, Op, IntPart[1],
                                      BlockIds, StackDeltas, RelocationSymbols);
            else if (Target == "sscanf" && Logger->Scan &&
                     singleNameConversion(*Img, Func, Blk, IntPart, BlockIds,
                                          StackDeltas))
              Count = 3;
          }
          if (Count && *Count <= IntPart.size() &&
              IntPartSlots[*Count - 1] == int(*Count - 1)) {
            for (size_t J = *Count; J < IntPart.size(); ++J)
              if (IntPart[J].Kind == MedVar::Param &&
                  !PromotedBefore.count(IntPart[J].RegOff))
                PromoteParams.erase(IntPart[J].RegOff);
            IntPart.resize(*Count);
            IntPartSlots.resize(*Count);
            Known = *Count;
          }
        }
        // The most a callee of fixed arity takes at any of the run's calls.
        std::optional<int> ArityBound;
        if (ArityBounds && Img && !CI.IsIndirect)
          if (const auto Found = ArityBounds->find(
                  fixedArityCalleeName(*Img, FuncNames, RelocationSymbols, Op));
              Found != ArityBounds->end())
            ArityBound = Found->second;
        // For a locally loaded SysV callback, find the entire suffix
        // lacking setup on some path. A later established argument still
        // fixes the positions of all preceding slots. Targets selected
        // on different incoming edges need not have the same signature.
        // A null check can separate the load from its use. A single
        // normal predecessor still gives that call a single target load.
        const auto LocalTarget = [&] {
          const auto *Load = DefSites.find(Op.Inputs[0]).Block;
          return Load == &Blk ||
                 (BlockIds.unique() && Blk.ExceptionalPreds.empty() &&
                  Blk.Preds.size() == 1 &&
                  BlockIds.first(Blk.Preds.front()) == Load);
        };
        size_t PartialTail = IntPart.size();
        bool CheckedDispatchSave = false;
        if (TheArch == Arch::X64 && Fmt == BinaryFormat::ELF &&
            TargetLoadBase && Op.NumInputs == 1 && LocalTarget()) {
          for (size_t J = PartialTail; J; --J) {
            const int Slot = IntPartSlots[J - 1];
            if (Slot <= 0 || Slot < Known)
              break;
            if (SetInBlock[Slot] ||
                !PartialCallbackRegister(IntPart[J - 1], IntParamRegs[Slot]))
              continue;
            if (J != PartialTail) {
              if (!Img || Func.SkippedSSA || !Func.CompleteLiftCoverage ||
                  Op.IsTailCall || Op.IntegerCallSignature ||
                  Op.CalleeStackArgs >= 0 ||
                  CI.ArgumentsInCalleeRegisterOrder || !FoundFP.empty() ||
                  !isLinuxKernelTypeImage(*Img) ||
                  Img->functionHasBytePatch(Func.Entry) ||
                  !x86LinuxDispatchRegister(*Img, Op))
                break;
              // A word at the call SP can be a save of the trailing GPR.
              // Require the same value and an immediate reload into that GPR.
              size_t End = PartialTail;
              if (!StackPart.empty()) {
                if (StackPart.size() != 1 || StackPartOffsets.front() != 0 ||
                    End != IntPart.size() || StackPart.front().isConst() ||
                    StackPart.front() != IntPart.back() ||
                    StackPart.front().Size != TRI.PointerSize)
                  break;
                // The matching store already used the last register. A
                // gap in setup cannot distinguish a save from a genuine
                // argument. Leave that decision to the full reload proof.
                CheckedDispatchSave = true;
                if (OI + 2 >= Blk.Ops.size())
                  break;
                const auto &Load = Blk.Ops[OI + 1];
                const auto &Copy = Blk.Ops[OI + 2];
                if (Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
                    Load.Output.Size != TRI.PointerSize ||
                    CallRelativeStackOffset(Load.Inputs[0]) != 0 ||
                    Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
                    Copy.Inputs[0] != Load.Output ||
                    Copy.Output.Kind != MedVar::Reg ||
                    Copy.Output.RegOff != IntParamRegs[IntPartSlots.back()] ||
                    Copy.Output.Size != TRI.PointerSize)
                  break;
                --End;
              }
              const auto *Pred = BlockIds.unique() &&
                                         Blk.ExceptionalPreds.empty() &&
                                         Blk.Preds.size() == 1
                                     ? BlockIds.first(Blk.Preds.front())
                                     : nullptr;
              auto Args = llvm::ArrayRef(IntPart);
              if (!llvm::all_of(
                      Args.slice(J, End - J), [&](const MedVar &Word) {
                        return dispatchScratch(DefSites, Word, *TargetLoadBase,
                                               Args.take_front(J - 1), Pred);
                      }))
                break;
            }
            PartialTail = J - 1;
          }
        }
        // A previous call can leave one path without an argument. When
        // recovering an optimized body, the clobber itself may be gone.
        // Drop only an unread suffix lacking a value on some path. A
        // later argument retains its position, including preceding holes.
        size_t UnreadTail = IntPart.size();
        if (EntryInputs && StackPart.empty())
          while (UnreadTail) {
            const auto Slot = IntPartSlots[UnreadTail - 1];
            if (!EntryInputs->Unread.test(Slot) ||
                setOnEveryWay(Func, IntPart[UnreadTail - 1], callLeftovers(),
                              DefSites))
              break;
            --UnreadTail;
          }
        for (size_t I = 0; I < IntPart.size(); ++I) {
          // An unsummarized callee can still read a word the previous
          // call destroyed. Preserve this required unknown through
          // projections that discard optional trailing clobbers.
          if (IntPartSlots[I] < ReadPrefix &&
              (IntPart[I].Kind == MedVar::Unspecified ||
               callLeftovers().containsForRegister(
                   IntPart[I], IntParamRegs[IntPartSlots[I]])))
            IntPart[I] = ReadUnknownArgument::make(IntPart[I].Size, TheArch);
          if (IntPartSlots[I] < Known)
            continue;
          const MedVar &Argument = IntPart[I];
          const uint64_t Register = IntParamRegs[IntPartSlots[I]];
          // Both the predecessor and gap scans can bring back a nested
          // PHI. A clobber on one arm cannot establish a trailing argument
          // of an untyped callback. An explicit write (including a W view)
          // or a declared input still owns its slot.
          const int Slot = IntPartSlots[I];
          const bool PartialPosition =
              UntypedWin64Callback && StackPart.empty() && !SetInBlock[Slot] &&
              (Argument.RegOff == Register ||
               (size_t(Slot) < FPParamRegs.size() &&
                Argument.RegOff == FPParamRegs[Slot])) &&
              PartialCallbackRegister(Argument, Argument.RegOff);
          const bool PartialSetup =
              PartialPosition || I >= PartialTail ||
              (UseIndirectSetup && !CheckedDispatchSave &&
               Op.IndirectArgumentGap &&
               IntPartSlots[I] >= Op.IndirectArgumentGap &&
               !HandedOnRegisters && FoundFP.empty()) ||
              ((TheArch == Arch::AArch64 ||
                (TheArch == Arch::ARM && IntPartSlots[I] > 0)) &&
               !SetInBlock[IntPartSlots[I]] &&
               PartialCallbackRegister(Argument, Register));
          const bool LeftByCall =
              PartialSetup || I >= UnreadTail ||
              callLeftovers().containsForRegister(Argument, Register) ||
              // A register no way into an indirect call sets passes nothing
              // to it, whatever joins bring its leftovers there: a loop
              // whose last call leaves RDX passes no RDX to the callback at
              // its head.
              ((LoggerBank || UnboundIndirect) &&
               leftOnlyGarbage(Argument, Register));
          // A compiler sets each argument of a call on every way to it, so a
          // direct callee nothing describes reads no register that every way
          // into the call leaves holding only what an earlier call left
          // there or what no parameter brought in.  A write on any way keeps
          // a later register, since one call instruction can serve calls of
          // different arity (cross-jumped `printf("%d", x)` and
          // `printf("hi")`).  Not the first: a callee that takes an argument
          // takes its first on every call, a variadic one its first named
          // parameter, so where some way leaves only a leftover there the
          // call takes none (gawk's `mpfr_set_erangeflag` after a branch only
          // one side of which sets RDI, with a call on the other).  Nor any
          // register past it where the call's setup loads no count of vector
          // registers (MedOp::NoVectorCount): a call of a callee of fixed
          // arity passes each of its arguments on every way, so a register
          // some way leaves holding a leftover passes none (vdbe.o's
          // `sqlite3VdbeMemSetNull`, which takes one pointer).  Nor any at or
          // past the first such register of any call of that callee in the
          // run (fixedArityBounds): every call of it passes the same.
          const bool LeftOnlyGarbage =
              !LeftByCall && !CI.IsIndirect && CalleeRegArgs < 0 &&
              TheArch == Arch::X64 && Fmt == BinaryFormat::ELF &&
              !CI.ArgumentsInCalleeRegisterOrder && !UseExternalArity &&
              !UseVariableArity && !IntegerSummary && !HeaderVariadic &&
              (leftOnlyGarbage(Argument, Register) ||
               (IsDirectImport && I + 1 == IntPart.size() &&
                StackPart.empty() && Op.VariadicVectorCount < 0 &&
                !Op.IntegerCallSignature &&
                optionalTableIndex(Func, Blk, DefSites, Register, IntPart)) ||
               ((IntPartSlots[I] == 0 ||
                 Op.VariadicVectorCount == MedOp::NoVectorCount) &&
                leftGarbageOnSomeWay(Argument, Register)) ||
               (ArityBound && IntPartSlots[I] >= *ArityBound));
          // An unresolved SysV call has no proof that it consumes a slot
          // supplied only on some edges. Keep it in its machine position
          // until here so later scratch writes cannot slide into its place.
          const bool CheckJoin = CI.IsIndirect && TheArch == Arch::X64 &&
                                 Fmt == BinaryFormat::ELF &&
                                 !CI.ArgumentsInCalleeRegisterOrder &&
                                 !UseExternalArity && !UseVariableArity &&
                                 !IntegerSummary && !HeaderVariadic;
          if (!LeftByCall && !LeftOnlyGarbage) {
            if (!CheckJoin)
              continue;
            const auto Site = DefSites.find(Argument);
            // Entry scratch can reach this join through intermediate
            // blocks as well. Follow nested PHIs only when all leaves are
            // unbound entry words or call kills and at least one is a kill.
            if (!Site.Phi || Site.Ambiguous ||
                (!leftOnlyGarbage(Argument, Register) &&
                 !llvm::any_of(Site.Phi->Args, [&](const auto &Arm) {
                   const auto &[Pred, Value] = Arm;
                   const auto *Entry = BlockIds.first(Pred);
                   if (!Entry || Entry->StartAddr != Func.Entry ||
                       !Entry->Preds.empty() ||
                       !Entry->ExceptionalPreds.empty() ||
                       Value.Kind != MedVar::Reg || Value.SSAVer > 0 ||
                       Value.RegOff != IntParamRegs[IntPartSlots[I]])
                     return false;
                   // SSA version zero can also name the first real write.
                   // Do not treat such a definition as an entry register.
                   const auto Definition = DefSites.find(Value);
                   if (Definition.Ambiguous || Definition.Phi ||
                       (Definition.Op &&
                        (Definition.Block != Entry ||
                         !med_calling_conv_detail::isEntryLiveInCopy(
                             *Definition.Op, Value.RegOff))))
                     return false;
                   return llvm::none_of(Func.Params, [&](const MedVar &Param) {
                     return Param.RegOff == Value.RegOff;
                   });
                 })))
              continue;
          }
          // An indirect call has no callee to say its stack slots are
          // arguments, nor has a variadic one for those past its named
          // parameters.  Where integer arguments fill every register before
          // the stack, a register no one set below them shows they are not
          // (an -O0 spill near the call).  Apple's arm64 passes variadic
          // arguments on the stack alone.
          const bool OpenStackArguments =
              CI.IsIndirect ||
              (OpenVariadicArity &&
               !(Convention && Convention->VariadicArgumentsOnStack));
          const bool NoStackArguments =
              StackPart.empty() || (OpenStackArguments && !PositionalSlots);
          if (NoStackArguments) {
            // Where integer and floating arguments share positions (Win64),
            // later setup still establishes the unknown positions between:
            // a position this call's block writes, after any earlier call,
            // in either of its registers. A value merely live there (a list
            // node a search loop left in R9) sets nothing. A separate integer
            // bank is consecutive: a register written past a leftover, such
            // as clang's alignment `pop rcx` before a tail call, sets no
            // argument of this call.
            const auto SetForCall = [&](size_t Slot) {
              for (size_t K = OI; K-- > 0;) {
                const MedOp &Prev = Blk.Ops[K];
                if (Prev.Opcode == NdOp::CALL ||
                    Prev.Opcode == NdOp::INDIR_CALL)
                  return false;
                if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size &&
                    (Prev.Output.RegOff == IntParamRegs[Slot] ||
                     (Slot < FPParamRegs.size() &&
                      Prev.Output.RegOff == FPParamRegs[Slot])))
                  return true;
              }
              return false;
            };
            bool LaterSetup = false;
            for (size_t J = I + 1; PositionalSlots && J < IntPart.size(); ++J)
              LaterSetup |= !callLeftovers().containsForRegister(
                                IntPart[J], IntParamRegs[IntPartSlots[J]]) &&
                            SetForCall(IntPartSlots[J]);
            if (LaterSetup)
              continue;
            for (size_t J = I; J < IntPart.size(); ++J)
              if (IntPart[J].Kind == MedVar::Param &&
                  !PromotedBefore.count(IntPart[J].RegOff))
                PromoteParams.erase(IntPart[J].RegOff);
            CI.LeftoverRegisterArgIdx = IntPartSlots[I];
            // Losing this suffix can expose the callback itself as the
            // last remaining register. It no longer has a higher argument
            // to justify passing it as data.
            size_t Keep = I;
            if (PartialSetup && I && IntPartSlots[I - 1] >= Known &&
                Op.NumInputs && !Op.Inputs[0].isConst() &&
                IntPart[I - 1] == Op.Inputs[0]) {
              CI.TargetRegisterArgIdx = IntPartSlots[I - 1];
              --Keep;
            }
            IntPart.resize(Keep);
            IntPartSlots.resize(Keep);
            StackPart.clear();
            StackPartOffsets.clear();
            break;
          }
          IntPart[I] =
              MedVar::makeConst(0, static_cast<uint16_t>(TRI.PointerSize));
        }
      }
      // AAPCS64: a pair store may initialize two independent output objects
      // (and more stores can follow). Keep the entire candidate list on any
      // gap, narrow store or unaddressed word. The stores themselves stay.
      if (TheArch == Arch::AArch64 && UnboundIndirect &&
          StackPart.size() >= 2 && !IsTailJump &&
          StackPart.size() <= size_t(FirstUnalignedWord) && !GoArgumentLayout &&
          !IndirectSretSetup && !OpenVariadicArity && FoundFP.empty() &&
          HaveCallSpDelta && Func.CompleteLiftCoverage && !Func.SkippedSSA &&
          !IntPartSlots.empty() &&
          size_t(IntPartSlots.back() + 1) == IntPart.size() &&
          llvm::all_of(llvm::enumerate(StackPart),
                       [&](auto Item) {
                         return Item.value().Size == TRI.PointerSize &&
                                Item.value().Kind != MedVar::Unspecified &&
                                StackPartOffsets[Item.index()] ==
                                    int64_t(Item.index()) * TRI.PointerSize;
                       }) &&
          aapcs64OutputWords(Img, Op, IntPart, NumIntParamRegs,
                             StackPart.size(), CallSpDelta,
                             CallRelativeStackOffset)) {
        StackPart.clear();
        StackPartOffsets.clear();
      }
      // A predecessor can spill the caller's incoming registers into its
      // own frame. Where this block reloads a word into that same argument
      // register, the predecessor store is the home of the register, not
      // evidence for another copy on the stack. Only trim a suffix: leave a
      // real outgoing store, a reused home and all declared slots in place.
      if (UnboundIndirect && !StackPart.empty() && !Func.SkippedSSA &&
          !Op.IsTailCall && !IsTailJump && !Op.ExactArguments &&
          !Op.SourceCallHint && !Op.IntegerCallSignature &&
          !Op.ScalarCallSignature && !PrototypeArguments && !IntegerSummary &&
          !GoArgumentLayout && Op.NumInputs == 1 && CalleeArgs < 0 &&
          Op.CalleeStackArgs < 0 && Op.CalleeRegisterArgs < 0 &&
          FoundFP.empty() && HaveCallSpDelta && CallSpDelta < 0 &&
          CallLayout.CallStackBase == 0 &&
          IntPart.size() == IntParamRegs.size() &&
          CallLayout.SlotBytes == TRI.PointerSize) {
        const auto ReloadedHome = [&](const MedVar &V, int64_t Offset) {
          if (V.Size != CallLayout.SlotBytes || StoredHere.count(Offset) ||
              !isIncomingRegisterParameter(&Func, V) ||
              !isEntryLiveInValue(Func, V, V.RegOff))
            return false;
          const auto At = ReachingStackStores.find(Offset);
          if (At == ReachingStackStores.end() || At->second != V ||
              At->second.Size != V.Size)
            return false;
          const auto Register = llvm::find(IntParamRegs, V.RegOff);
          if (Register == IntParamRegs.end())
            return false;
          const size_t I = Register - IntParamRegs.begin();
          if (IntPartSlots[I] != int(I) || IntPart[I].Size != V.Size)
            return false;
          const auto D = DefSites.find(IntPart[I]);
          if (D.Ambiguous || D.Block != &Blk || !D.Op ||
              D.Op->Opcode != NdOp::LOAD || D.Op->NumInputs != 1 ||
              D.Op->Output.Size != V.Size ||
              D.Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
              D.Op->MemoryOrdering != NdMemoryOrdering::None)
            return false;
          const auto Where = StackDeltas.query(D.Op->Inputs[0]);
          return Where &&
                 isSourcePrivateFrameAccess(Func, TheArch, Fmt, *Where,
                                            V.Size) &&
                 *Where == CallSpDelta + Offset;
        };
        while (!StackPart.empty() &&
               ReloadedHome(StackPart.back(), StackPartOffsets.back())) {
          StackPart.pop_back();
          StackPartOffsets.pop_back();
        }
      }
      // An initializer at the call SP can belong to a local object, even
      // when the caller writes just a byte of the first stack slot.
      // If the callback receives that very address in a GPR before the
      // integer bank fills, it is not a separate overflow word. Keep the
      // store itself, disjoint slots and all declared argument layouts.
      if (UnboundIndirect && TheArch == Arch::X64 && Fmt == BinaryFormat::ELF &&
          !IntegerSummary && !Op.SourceCallHint && !Op.IntegerCallSignature &&
          Op.NumInputs == 1 && Op.CalleeStackArgs < 0 && FoundFP.empty() &&
          StackPart.size() == 1 && StackPart.front().Size &&
          StackPart.front().Size <= TRI.PointerSize &&
          StackPartOffsets.front() == 0 && !IntPart.empty() &&
          IntPartSlots.back() + 1 < NumIntParamRegs &&
          llvm::any_of(
              IntPart,
              [&](const MedVar &Arg) {
                return Arg.Size == TRI.PointerSize && !Arg.isConst() &&
                       CallRelativeStackOffset(Arg) == 0;
              })) {
        StackPart.clear();
        StackPartOffsets.clear();
      }
      // A callee's stack parameters follow all of its register positions, read
      // or not, so a call that reaches them passes those positions too.  Go's
      // follow the registers the callee takes.
      if (!CI.IsIndirect && !PositionalSlots && !HeaderVariadic &&
          !OpenVariadicArity && !StackPart.empty() &&
          CalleeArgs > StackArgBase && !GoArgumentLayout)
        ZeroedRegArgs = std::max(ZeroedRegArgs, StackArgBase);
      // A variadic routine of the image reads, past its named parameters, as
      // many arguments as its format names where the last of them is a
      // constant printf format: `printk("...\n")` passes the format alone,
      // whatever else the argument registers hold.  With no such format, a
      // register some path brings only what an earlier call left there was
      // set for no argument, as a compiler sets each on every way to the
      // call.  What the call's own block sets stays an argument either way:
      // a routine whose last named parameter only looks like a format reads
      // what its caller passes.
      // The Linux slowpath helpers have a declared printf contract. Even a
      // value written in the call block may just be the WARN_ONCE flag, or
      // the page used to address it. It is not an extra format operand.
      const bool KernelLog =
          TheArch == Arch::X64 && Fmt == BinaryFormat::ELF && Img &&
          !CI.IsIndirect && !IsDirectImport && !IsRelocExtern &&
          !PatchedCallee && !HeaderVariadic && !PrototypeArguments &&
          !Op.SourceCallHint &&
          (CI.TargetName == "__warn_printk" || CI.TargetName == "_printk" ||
           CI.TargetName == "panic") &&
          isLinuxKernelTypeImage(*Img) && Img->isCodeAddress(CI.TargetAddr);
      if (KernelLog) {
        FormatPrefix = 1;
        Printk = CI.TargetName == "_printk";
      }
      std::optional<size_t> CallbackWords;
      if (TheArch == Arch::X64 && Fmt == BinaryFormat::ELF && Img &&
          Func.Name == "print_bpf_insn" && CI.IsIndirect && !HeaderVariadic &&
          !PrototypeArguments && FoundFP.empty() && IntPart.size() >= 3 &&
          IntPartSlots.front() == 0 &&
          IntPartSlots.back() + 1 == static_cast<int>(IntPart.size())) {
        CallbackWords =
            bpfPrinterArity(*Img, Func, Blk, Op, IntPart, StackPart.size(),
                            StackDeltas, RelocationSymbols);
        if (CallbackWords &&
            *CallbackWords <= IntPart.size() + StackPart.size()) {
          FormatPrefix = 2;
          ZeroedRegArgs = std::min(ZeroedRegArgs, int(*CallbackWords));
        } else
          CallbackWords.reset();
      }
      const bool ModuleNames =
          Logger &&
          Logger->Form == X86LinuxPatchSites::Logger::Prefix::WaitFlag &&
          TheArch == Arch::X64 && IntPart.size() > Logger->FixedCount &&
          StackPart.empty() && FoundFP.empty() &&
          IntPartSlots[Logger->formatIndex()] == int(Logger->formatIndex()) &&
          plainModuleNames(*Img, DefSites, IntPart[Logger->formatIndex()],
                           RelocationSymbols, *Logger);
      // Reuse the trimming proof only. The declaration still comes
      // from the logger (int(bool, const char *, ...)), not printk.
      const int ExactPrefix = ModuleNames ? Logger->FixedCount : FormatPrefix;
      // A printf-family import reads no more either. After a loop that prints
      // with it, what the loop left in the registers past the format is known
      // on no path.
      // A Windows ARM64 catch continuation can supply X1 where the ordinary
      // predecessor left it clobbered. A CRT import with a proved literal
      // format reads only its named words, independently of that merge.
      const auto *Arm64Import = TheArch == Arch::AArch64 && Img &&
                                        Fmt == BinaryFormat::COFF &&
                                        (IsDirectImport || IsIndirectImport)
                                    ? Img->findImportAt(CI.TargetAddr)
                                    : nullptr;
      const bool Arm64Print =
          Arm64Import &&
          (coff_loader::isUCRTStdioProvider(Arm64Import->Module) ||
           coff_loader::isX86LegacyCRTProvider(Arm64Import->Module)) &&
          libc::libcPrintfFormat(Arm64Import->Name);
      const auto *ImportedPrint =
          (TheArch == Arch::X64 || Arm64Print) && Fmt == BinaryFormat::COFF &&
                  (IsDirectImport || IsIndirectImport) && !PatchedCallee &&
                  !PrototypeArguments && !Op.SourceCallHint
              ? libc::libcPrintfFormat(Arm64Print ? Arm64Import->Name
                                                  : CI.TargetName)
              : nullptr;
      const int Prefix = ExactPrefix     ? ExactPrefix
                         : ImportedPrint ? int(ImportedPrint->ParamCount)
                                         : CalleeRegArgs;
      // A single immutable format proves both the stack boundary and
      // which register arguments consume only Wn. A merged or writable
      // format cannot justify projecting a narrower value at the join.
      if (TheArch == Arch::AArch64 && FormatPrefix && !LogTypes &&
          (!StackPart.empty() ||
           IntPart.size() > static_cast<size_t>(FormatPrefix)))
        ReadLogTypes();
      if (IntRegArgsApply && !EFIRuntime &&
          (OpenVariadicArity || ExactPrefix || ImportedPrint) && Img &&
          Prefix > 0 && static_cast<size_t>(Prefix) < IntPart.size() &&
          (StackPart.empty() || KernelLog || LogTypes) && FoundFP.empty() &&
          IntPartSlots[Prefix - 1] == Prefix - 1) {
        std::optional<size_t> Keep;
        if (CallbackWords)
          Keep = CallbackWords;
        else if (ModuleNames)
          Keep = Prefix;
        else if (LogTypes)
          Keep = Prefix + LogTypes->size();
        else if (const auto Formats = constantsHeld(
                     IntPart[Prefix - 1], DefSites, 0,
                     /*KernelFormat=*/ExactPrefix && Img->AArch64LinuxKernel)) {
          for (const uint64_t Format : *Formats) {
            const auto Named =
                formatIntegerArguments(*Img, Format, /*SingleWord=*/Arm64Print,
                                       /*PlainInitialText=*/false,
                                       KernelLog ? RelocationSymbols : nullptr);
            if (!Named) {
              Keep.reset();
              break;
            }
            Keep = std::max(Keep.value_or(0), Prefix + *Named);
          }
        }
        const auto MayHoldLeftover = [&](const MedVar &V) {
          std::vector<MedVar> Work{V};
          std::set<std::tuple<int, int, int, uint64_t>> Seen;
          while (!Work.empty() && Seen.size() < 64) {
            const MedVar Each = Work.back();
            Work.pop_back();
            if (!Seen.emplace(Each.Kind, Each.Id, Each.SSAVer, Each.RegOff)
                     .second)
              continue;
            if (callLeftovers().contains(Each))
              return true;
            if (const MedDefSite Site = DefSites.find(Each); Site.Phi)
              for (const auto &Arg : Site.Phi->Args)
                Work.push_back(Arg.second);
          }
          return false;
        };
        if (!Keep && !ExactPrefix && !Arm64Print)
          for (size_t I = Prefix; I < IntPart.size(); ++I)
            if (!SetInBlock[IntPartSlots[I]] && MayHoldLeftover(IntPart[I])) {
              Keep = I;
              break;
            }
        if (Keep && !ExactPrefix)
          for (size_t I = *Keep; I < IntPart.size(); ++I)
            if (SetInBlock[IntPartSlots[I]])
              Keep = I + 1;
        // Keep every required word in ABI order. A missing position is
        // not evidence for discarding a later one.
        if (Keep && (KernelLog || (LogTypes && !StackPart.empty()))) {
          const size_t Registers = std::min(*Keep, IntParamRegs.size());
          const size_t Slots = *Keep - Registers;
          if (Registers && Registers <= IntPartSlots.size() &&
              IntPartSlots[Registers - 1] == static_cast<int>(Registers - 1) &&
              (!Slots ||
               (LogTypes && Slots <= StackPart.size() &&
                StackPartOffsets[Slots - 1] == static_cast<int64_t>(Slots - 1) *
                                                   IntegerLayout.SlotBytes))) {
            StackPart.resize(Slots);
            StackPartOffsets.resize(Slots);
            ZeroedRegArgs = std::min(ZeroedRegArgs, static_cast<int>(*Keep));
          } else {
            Keep.reset();
          }
        }
        if (Keep && *Keep < IntPart.size()) {
          for (size_t J = *Keep; J < IntPart.size(); ++J)
            if (IntPart[J].Kind == MedVar::Param &&
                !PromotedBefore.count(IntPart[J].RegOff))
              PromoteParams.erase(IntPart[J].RegOff);
          IntPart.resize(*Keep);
          IntPartSlots.resize(*Keep);
        }
      }
      while (static_cast<int>(IntPart.size()) < ZeroedRegArgs)
        IntPart.push_back(
            MedVar::makeConst(0, static_cast<uint16_t>(TRI.PointerSize)));
      // A variadic callee that takes its vector argument registers as
      // parameters (System V) takes every integer and vector argument
      // register, which a call passes in that order before its stack
      // arguments.  One the caller never set passes zero: the callee only
      // saves it, and va_arg reads no more arguments than a caller passes.
      // A stack argument follows them all, so each keeps its place then.
      // Otherwise the vector registers past the count the call loads in AL
      // are none (the callee skips saving them), and with no vector argument
      // after them the integer registers the call leaves unset are none
      // either: nothing past them needs their places.
      // The first integer position so filled, which a C call of the
      // routine's `...` passes none of (MedCallInfo::ZeroFilledIntegerArg).
      std::optional<size_t> IntegerFill;
      if (!CI.IsIndirect && CalleeHasFP && VectorArgumentCallees &&
          VectorArgumentCallees->count(FPEntry)) {
        int Vectors = CalleeFPArity->at(FPEntry);
        if (Op.VariadicVectorCount >= 0 && StackPart.empty())
          Vectors = std::min<int>(Vectors, Op.VariadicVectorCount);
        if ((Vectors > 0 || !FoundFP.empty() || !StackPart.empty()) &&
            static_cast<int>(IntPart.size()) < IntCap) {
          IntegerFill = IntPart.size();
          while (static_cast<int>(IntPart.size()) < IntCap)
            IntPart.push_back(
                MedVar::makeConst(0, static_cast<uint16_t>(TRI.PointerSize)));
        }
        const uint16_t VectorBytes =
            TRI.FPABIRegWidth ? TRI.FPABIRegWidth
                              : static_cast<uint16_t>(TRI.VecRegStride);
        while (static_cast<int>(FoundFP.size()) < Vectors)
          FoundFP.push_back(MedVar::makeConst(0, VectorBytes));
      }
      // Bounded libc varargs consume no register beyond their published
      // maximum, even when the caller left a scratch value there. Reuse the
      // forwarding contract rather than treating a variadic declaration as
      // permission to observe every volatile register. Explicit prototypes
      // and patched callees retain their own argument contract.
      if (!PatchedCallee && !PrototypeArguments &&
          (IsDirectImport || IsIndirectImport)) {
        if (auto Maximum = boundedLibcArgumentCount(Img, CI.TargetName)) {
          // syscall's first argument selects the kernel contract, whose
          // arity is shared with direct supervisor-call lowering. The libc
          // wrapper forwards machine words to that handler.
          // Unknown numbers or a non-Linux image retain the published bound.
          if (Img && runsUnderLinux(*Img) &&
              libc::routineOfSymbol(CI.TargetName, LibC) == "syscall" &&
              (!IntPart.empty() || !StackPart.empty())) {
            const auto Numbers = constantsHeld(
                IntPart.empty() ? StackPart.front() : IntPart.front(),
                DefSites);
            if (Numbers && !Numbers->empty()) {
              size_t Read = 0;
              for (uint64_t Number : *Numbers) {
                Read = std::max(Read, *boundedLibcArgumentCount(
                                          Img, CI.TargetName, Number));
              }
              Maximum = Read;
            }
          }
          const auto Trim = [&](auto &Part, size_t Keep) {
            for (size_t I = Keep; I < Part.size(); ++I)
              if (Part[I].Kind == MedVar::Param &&
                  !PromotedBefore.count(Part[I].RegOff))
                PromoteParams.erase(Part[I].RegOff);
            Part.resize(std::min(Keep, Part.size()));
          };
          Trim(IntPart, *Maximum);
          IntPartSlots.resize(std::min(IntPartSlots.size(), IntPart.size()));
          Trim(FoundFP, 0);
          Trim(StackPart, *Maximum - IntPart.size());
          StackPartOffsets.resize(
              std::min(StackPartOffsets.size(), StackPart.size()));
        }
      }
      bool DirectSret = false;
      if (!CI.IsIndirect && !IsRelocExtern && CalleeHasSret) {
        auto SIt = CalleeHasSret->find(CI.TargetAddr);
        DirectSret = SIt != CalleeHasSret->end() && SIt->second;
      }
      const bool HasResultPointer =
          TRI.indirectResultReg() &&
          (DirectSret || (IndirectSretSetup && !HeaderVariadic));
      // This bound counts integer registers and stack arguments, not the
      // independent FP bank. Apply it before combining the banks, so an FP
      // input cannot be removed and replaced by the hidden result pointer.
      if (HasResultPointer && CalleeArgs >= 0) {
        IntPart.resize(std::min(IntPart.size(), size_t(CalleeArgs)));
        IntPartSlots.resize(std::min(IntPartSlots.size(), IntPart.size()));
        StackPart.resize(
            std::min(StackPart.size(), size_t(CalleeArgs) - IntPart.size()));
        StackPartOffsets.resize(
            std::min(StackPartOffsets.size(), StackPart.size()));
      }
      if (Print && IntPart.empty() && FoundFP.empty() && !StackPart.empty()) {
        // Use the same byte sources that formed the recovered argument.
        // Equal values from a different store are not interchangeable.
        const auto Reaching = [&](size_t Slot, unsigned At,
                                  const MedVar &Value) {
          const int K = StackArgBase + static_cast<int>(Slot);
          const auto It = PartialSlots.find(K);
          if (It == PartialSlots.end() || It->second.size() < At + Value.Size ||
              Found[K] != StackPart[Slot])
            return 0u;
          unsigned Count = 0;
          for (unsigned I = 0; I < Value.Size; ++I) {
            const auto &Byte = It->second[At + I];
            if (Byte.Source == &Value && Byte.Offset == I)
              ++Count;
          }
          return Count;
        };
        if (const auto Words = PushedWords->printfSpills(
                Ctx, *Print, StackPart, StackPartOffsets, Reaching)) {
          StackPart.resize(*Words);
          StackPartOffsets.resize(*Words);
          // A second scan of an IAT call would append the same locals
          // that the outgoing stores and reloads just separated.
          CI.StackAddressSetup = true;
        }
      }
      bool CompleteLogger = false;
      // Discard adjacent locals only after the entire proved argument
      // run is present, including both physical slots of wide integers.
      if (LoggerWords && IntPart.empty() && FoundFP.empty() &&
          *LoggerWords <= StackPart.size() &&
          StackPartOffsets.size() == StackPart.size()) {
        size_t I = 0;
        while (I < *LoggerWords && StackPart[I].Size == 4 &&
               StackPartOffsets[I] == static_cast<int64_t>(4 * I))
          ++I;
        if (I == *LoggerWords) {
          CompleteLogger = true;
          if (FormatChoice)
            FormatChoice->Inputs[1].Provenance =
                FormatChoice->Inputs[2].Provenance =
                    ConstantAddressProvenance::DataAddress;
          StackPart.resize(I);
          StackPartOffsets.resize(I);
          // cdecl reaches the format through stack stores, not through
          // LowToMed's register binder. Carry the same exact operands
          // into HighC and LLVM only after proving every stack position.
          if (LoggerPointers && I <= limits::kMaxBoundSourceCallArgs &&
              Op.NumInputs == 1 && !Op.SourceCallHint &&
              !Op.ScalarCallSignature && !Op.IntegerCallSignature &&
              CI.Args.empty()) {
            for (const auto &Word : StackPart)
              Op.addInput(Word);
            Op.ExactArguments = true;
            Op.ExactPointerInputs = LoggerPointers;
          }
        }
      }
      // A refused body can still prove a prefix of physical reads at the
      // original entry. It never overrides a recovered signature.
      const int RequiredRegisters =
          std::max(DirectRegisterArguments, ReadPrefix);
      // A call-block PHI may forward the original argument on just one
      // edge. On AArch64 the first trip can pass an incoming X register
      // that the backedge overwrites. Select only an established slot,
      // never a trailing scratch PHI. MIPS needs an internal arity proof.
      const bool AArch64LoopSlot =
          TheArch == Arch::AArch64 && !CI.IsIndirect && !GoArgumentLayout &&
          !GoAssemblyFuncValueCall && !Func.SourceParametersBound &&
          !Func.StackArgumentsOnly && !Func.IsVariadic && !Func.SkippedSSA;
      const bool MipsInternalSlot =
          (isMIPSN32(TheArch) || isMIPSN64(TheArch)) &&
          Fmt == BinaryFormat::ELF && RequiredRegisters > 0 && !ExternalArity &&
          !Op.SourceCallHint && !Op.IntegerCallSignature &&
          !Op.ScalarCallSignature;
      if ((AArch64LoopSlot || MipsInternalSlot) && !Func.SourceTypeHint &&
          !Func.ExactRegisterParameters && !Blk.Phis.empty() &&
          IntPartSlots.size() == IntPart.size()) {
        for (size_t I = 0; I < IntPart.size(); ++I) {
          const int K = IntPartSlots[I];
          const auto &V = IntPart[I];
          if (K < 0 || V.Kind != MedVar::Reg ||
              K != DefaultIntegerLayout.registerIndex(V.RegOff) ||
              !takesIncomingRegister(V.RegOff))
            continue;
          if (AArch64LoopSlot) {
            if (V.Size != TRI.PointerSize ||
                (K >= CalleeRegArgs &&
                 (K >= MaxRegArg || I + 1 == IntPartSlots.size())))
              continue;
          } else if (K >= RequiredRegisters || K >= NumIntParamRegs ||
                     V.RegOff != IntParamRegs[K] ||
                     V.Size != TRI.FullRegWidth || V.TheArch != TheArch ||
                     (Func.MaxRegisterArguments >= 0 &&
                      K >= Func.MaxRegisterArguments)) {
            continue;
          }
          const auto Site = DefSites.find(V);
          if (!Site.Phi || Site.Ambiguous || Site.Block != &Blk ||
              !safety::detail::sameRegisterOccurrence(Site.Phi->Output, V))
            continue;
          if (!ArgumentGraph)
            ArgumentGraph.emplace(Func);
          size_t Remaining = limits::kMaxCallSetupStackProofWork;
          if (incomingArgumentOnPhiEdge(Func, Blk, *Site.Phi, *ArgumentGraph,
                                        Remaining, Ctx.CallIdx))
            PromoteParams.emplace(V.RegOff, V);
        }
      }
      // i386 can move EDX:EAX to ECX:EDX or push an incoming word for
      // a later stack argument. Bind the original entry identity, not the
      // outgoing position. An unused register or a push around a call is
      // not an argument: require a consumed slot or an explicit setup
      // for a call without a summary.
      if (MayBindWord && FoundFP.empty() && (LocalRegparm || CompleteLogger)) {
        for (size_t I = 0; I < IntPart.size(); ++I) {
          const int Slot = IntPartSlots[I];
          if (Slot < CalleeRegArgs ||
              (static_cast<size_t>(Slot) < RegparmSetup.size() &&
               RegparmSetup[Slot] >= 0))
            ForwardRegparm(IntPart[I]);
        }
        // The variadic callee takes no registers, but the caller may
        // have pushed its own regparm inputs into these proved slots.
        if (CompleteLogger) {
          for (const auto &Word : StackPart)
            ForwardRegparm(Word);
        } else if (CalleeRegArgs >= 0 && CalleeArgs > CalleeRegArgs &&
                   IntPart.size() == static_cast<size_t>(CalleeRegArgs))
          for (size_t I = 0;
               I < StackPart.size() && I < size_t(CalleeArgs - CalleeRegArgs);
               ++I)
            ForwardRegparm(StackPart[I]);
        // A saved register pushed before setup may simply be popped
        // back after the call. Require all three register assignments
        // and an outgoing store after this word's register was reused.
        if (!RegparmSetup.empty() && FirstStackStore >= 0 &&
            !StackPart.empty() && IntPart.size() == RegparmSetup.size() &&
            llvm::all_of(RegparmSetup, [](int J) { return J >= 0; })) {
          const MedVar &V = StackPart.front();
          if (V.Kind == MedVar::Reg && V.SSAVer == 0) {
            const int Slot = regToIntArgIdx(V.RegOff);
            if (Slot >= 0 && RegparmSetup[Slot] < FirstStackStore &&
                Blk.Ops[FirstStackStore].Inputs[1] == V && IntPart[Slot] != V)
              ForwardRegparm(V);
          }
        }
      }
      // AAPCS32 variadic imports use the base convention. A D-register
      // PHI left clobbered on some paths is not a second copy of the
      // anonymous doubleword. With one core word free the aligned pair
      // starts on the stack. Reload it where the callee would read it.
      if (TheArch == Arch::ARM && Fmt == BinaryFormat::ELF && IsDirectImport &&
          !CI.IsIndirect && !PatchedCallee && !PrototypeArguments &&
          !Op.SourceCallHint && StackPart.empty() && FoundFP.size() == 1 &&
          FoundFP.front().Kind == MedVar::Reg &&
          FoundFP.front().Size == sizeof(uint64_t) &&
          DefSites.find(FoundFP.front()).Phi &&
          leftGarbageOnSomeWay(FoundFP.front(), FoundFP.front().RegOff)) {
        const auto *Format = libc::libcPrintfFormat(CI.TargetName);
        if (Format &&
            Format->ParamCount == libc::varArgFixedCount(CI.TargetName, LibC)) {
          if (Format->ParamCount + 2 == IntParamRegs.size() &&
              IntPart.size() == IntParamRegs.size()) {
            FoundFP.clear();
          } else if (Format->ParamCount + 1 == IntParamRegs.size() &&
                     IntPart.size() == Format->ParamCount) {
            if (auto SP = armJoinedVariadicDoubleword(Ctx)) {
              MedOp Load;
              Load.Opcode = NdOp::LOAD;
              Load.Addr = Op.Addr;
              Load.OriginSeq = Op.OriginSeq;
              Load.Output.Kind = MedVar::Temp;
              Load.Output.Id = FreshId++;
              Load.Output.Size = sizeof(uint64_t);
              Load.Output.TheArch = TheArch;
              Load.addInput(*SP);
              StackPart.push_back(Load.Output);
              StackPartOffsets.push_back(0);
              CallLaneOps.push_back(std::move(Load));
              FoundFP.clear();
            }
          }
        }
      }
      if (WriterSlot && CI.IsIndirect && !IsIndirectImport &&
          !CI.ArgumentsInCalleeRegisterOrder && !IntegerSummary &&
          !CI.ArgumentsFromPrototype && !CI.SourceCalleeType &&
          !Op.SourceCallHint && !Op.ScalarCallSignature &&
          !Op.IntegerCallSignature && !Op.IsTailCall && Op.NumInputs == 1 &&
          FoundFP.empty() && StackPart.empty() && IntPart.size() >= 3 &&
          IntPartSlots[0] == 0 && IntPartSlots[1] == 1 &&
          IntPartSlots[2] == 2 && IntPart[0].Size == 8 &&
          IntPart[1].Size == 8 && IntPart[2].isConst() &&
          (IntPart[2].ConstVal == 4 || IntPart[2].ConstVal == 8)) {
        const auto Src = StackDeltas.query(IntPart[1]);
        const auto Slot = StackDeltas.query(*WriterSlot);
        if (Src && Slot && *Src >= *Slot + 8 && *Src <= -8 &&
            reloadsWriter(Op, Blk, *WriterSlot, DefSites)) {
          CI.ArgumentsFromPrototype = true;
          IntPart.resize(3);
          IntPartSlots.resize(3);
        }
      }
      if (KernelRegparm && CI.IsIndirect && !IsIndirectImport &&
          !CI.ArgumentsInCalleeRegisterOrder && !IntegerSummary &&
          !CI.ArgumentsFromPrototype && !CI.SourceCalleeType &&
          !UseVariableArity && !HeaderVariadic && !Op.SourceCallHint &&
          !Op.ScalarCallSignature && !Op.IntegerCallSignature &&
          !HasResultPointer && IntPart.empty() && FoundFP.empty() &&
          (Op.Output.Size == 4 || Op.Output.Size == 8) &&
          StackPartOffsets.size() == StackPart.size()) {
        const auto Args = i386DispatchArguments(
            *Img, Func, Blk, OI, StackDeltas, BlockIds,
            Convention->AlternateRegisterOrder, !StackPart.empty());
        // The initial value of an address-taken local can follow the
        // pushed words with no padding. It is not a second argument.
        // Keep every push before that home, and the store to the home.
        size_t Words = StackPart.size();
        if (HaveCallSpDelta && Words && !Args.empty()) {
          const auto LastHome = [&](const MedVar &Address) {
            const auto At = StackDeltas.query(Address);
            return At && *At < 0 &&
                   safety::detail::checkedStackOffset(*At, CallSpDelta,
                                                      /*Subtract=*/true) ==
                       StackPartOffsets[Words - 1];
          };
          // A dispatch pointer spilled at the bottom of the frame can
          // look like another outgoing word. Require the actual call
          // target to reload that exact slot, not merely an equal value.
          const auto Target = DefSites.find(Op.Inputs[0]);
          if (!Target.Ambiguous && Target.Block == &Blk && Target.Op &&
              Target.Op->Opcode == NdOp::LOAD && Target.Op->NumInputs == 1 &&
              Target.Op->Output.Size == 4 && LastHome(Target.Op->Inputs[0]))
            --Words;
          if (Words && llvm::any_of(Args, LastHome))
            --Words;
        }
        if (!Args.empty() && (!Words || Args.size() == 3) &&
            llvm::all_of(StackPart,
                         [](const MedVar &V) { return V.Size == 4; })) {
          StackPart.resize(Words);
          StackPartOffsets.resize(Words);
          IntPart.assign(Args.begin(), Args.end());
          CI.ArgumentsInCalleeRegisterOrder = true;
          // An unprototyped call would pass even the register words on
          // the stack. Preserve the existing return carrier separately.
          CI.SourceCalleeType = NdType::makeFunc(
              NdType::makeInt(Op.Output.Size, false),
              std::vector<TypeRef>(Args.size() + StackPart.size(),
                                   NdType::makeInt(4, false)));
        }
      }
      // The first stack slot follows all four register positions.  Where one
      // of them is unset, what lies there is no argument in its place: it is a
      // local that the caller keeps across the variadic call.
      if (Win64Stack && PositionalSlots && OpenVariadicArity &&
          !CI.IsIndirect && !CI.ArgumentsInCalleeRegisterOrder &&
          !HasResultPointer && FoundFP.empty() &&
          IntPart.size() < IntParamRegs.size()) {
        StackPart.clear();
        StackPartOffsets.clear();
      }
      // With a full integer prefix the trailing positions have unambiguous
      // byte offsets. Retain the observations even for an import stub with
      // no declaration: the positions describe this call, not its arity.
      const bool ImportSetup = Win64Stack && IsDirectImport && !PatchedCallee &&
                               !OpenVariadicArity && !Op.SourceCallHint &&
                               Op.NumInputs == 1 && !Op.CalleeVectorSlots &&
                               StackPartOffsets.size() == StackPart.size() &&
                               llvm::none_of(IntPart, [](const MedVar &Arg) {
                                 return Arg.Kind == MedVar::Unspecified;
                               });
      const bool IntegerOnlyTail =
          ((CI.ArgumentsFromPrototype && NoVectorArguments &&
            Op.CalleeRegisterArgs == static_cast<int>(IntParamRegs.size())) ||
           ImportSetup) &&
          !HeaderVariadic && !CI.ArgumentsInCalleeRegisterOrder &&
          !HasResultPointer && IntPart.size() == IntParamRegs.size() &&
          FoundFP.empty() && !StackPart.empty();
      if (!PositionalSlots || IntegerOnlyTail) {
        CI.IntegerRegisterArgCount = static_cast<int>(IntPart.size());
        CI.FloatingRegisterArgCount =
            static_cast<int>(std::min(FoundFP.size(), FPParamRegs.size()));
        // The stack values follow in Args: the FP overflow run, then the slot
        // model's arguments. A truncated FoundFP loses its last overflow
        // values.
        const size_t Overflow =
            FoundFP.size() - static_cast<size_t>(CI.FloatingRegisterArgCount);
        CI.StackArgumentOffsets.clear();
        CI.StackArgumentSlotBytes = 0;
        if (Overflow <= FPOverflowOffsets.size() &&
            IntegerLayout.SlotBytes > 0) {
          CI.StackArgumentOffsets.assign(FPOverflowOffsets.begin(),
                                         FPOverflowOffsets.begin() + Overflow);
          llvm::append_range(CI.StackArgumentOffsets, StackPartOffsets);
          if (llvm::all_of(CI.StackArgumentOffsets,
                           [](int64_t Offset) { return Offset >= 0; }))
            CI.StackArgumentSlotBytes =
                static_cast<uint16_t>(IntegerLayout.SlotBytes);
          else
            CI.StackArgumentOffsets.clear();
        }
      }
      // A count that leaves some of the words out, as that of the parameters
      // in front of `...`, or is only the least the call passes, tells none of
      // them from a local of the caller's.
      CI.StackArgumentsCounted =
          CompleteLogger ||
          (!OpenVariadicArity && !(UseVariableArity && MayCallAnother) &&
           llvm::all_of(StackPartOffsets, [&](int64_t Offset) {
             return StackArgBase + Offset / IntegerLayout.SlotBytes <
                    CalleeArgs;
           }));
      if (IntegerFill && *IntegerFill < IntPart.size())
        CI.ZeroFilledIntegerArg =
            static_cast<int>(CI.Args.size() + *IntegerFill);
      for (auto &A : IntPart)
        CI.Args.push_back(A);
      for (auto &A : FoundFP)
        CI.Args.push_back(A);
      for (auto &A : StackPart)
        CI.Args.push_back(A);

      // Where every variadic argument is on the stack (Darwin AArch64, i386
      // cdecl), a wrapper is variadic only when its exact recovered call
      // argument to a known va_list consumer is a pointer-width value derived
      // from the entry SP: its va_start points at its own incoming arguments,
      // which it passes on, and no register save area shows it.  CI.Args is
      // SSA-bound at this call site, so a later write to x2/x3 cannot be
      // mistaken for the consumed va_list.  Ordinary variadic calls and
      // ambiguous provenance remain unmarked.
      const bool StackVariadicArguments =
          VariadicOnStack ||
          (Convention && Convention->StackOnlyVariadicCallees);
      if (!CI.IsIndirect && StackVariadicArguments && !CI.Args.empty()) {
        const llvm::StringRef Bare = stripLeadingUnderscores(CI.TargetName);
        const bool InternalVaListConsumer =
            CalleeConsumesVaList &&
            CalleeConsumesVaList->count(CI.TargetAddr) != 0 &&
            CalleeConsumesVaList->at(CI.TargetAddr);
        if ((libc::isVaListConsumer(Bare) || InternalVaListConsumer) &&
            (InternalVaListConsumer || ExternalArity) &&
            (InternalVaListConsumer ||
             static_cast<int>(CI.Args.size()) == ExternalArity->IntArgs)) {
          const MedVar &VaListArg = CI.Args.back();
          if ((VaListArg.Kind == MedVar::Reg ||
               VaListArg.Kind == MedVar::Temp) &&
              VaListArg.Size == TRI.PointerSize) {
            if (auto Delta = exactEntrySpDelta(Func, TheArch, VaListArg);
                Delta && *Delta >= 0 &&
                *Delta <= limits::kVariadicOverflowBaseMax &&
                TRI.PointerSize > 0 && (*Delta % TRI.PointerSize) == 0) {
              // An i386 function that reaches its arguments by address was
              // found then, with the parameters it names
              // (detectCdeclStackParams).
              if (VariadicOnStack || !Func.IsVariadic)
                Func.VariadicOverflowBase = *Delta;
              Func.IsVariadic = true;
              if (InternalVaListConsumer) {
                const int FixedPrefix =
                    std::max(0, static_cast<int>(CI.Args.size()) - 1);
                // Its named parameters are register ones only where variadic
                // arguments leave the registers to them (Darwin); a cdecl
                // wrapper takes every one on the stack.
                if (CalleeRegArity && VariadicOnStack &&
                    (*CalleeRegArity)[Func.Entry] < FixedPrefix)
                  (*CalleeRegArity)[Func.Entry] = FixedPrefix;
                if (CalleeTotalArity &&
                    (*CalleeTotalArity)[Func.Entry] < FixedPrefix)
                  (*CalleeTotalArity)[Func.Entry] = FixedPrefix;
                if (CalleeIsVariadic)
                  (*CalleeIsVariadic)[Func.Entry] = true;
              }
            }
          }
        }
      }

      // Darwin AArch64 indirect variadic: a function pointer call with a
      // partial register prefix and separate stack-scalar outgoing stores
      // (`fp(n, a, b, c, d)`).  Mark the fixed prefix so the emitter declares
      // a variadic signature and LLVM places the tail on the stack (Darwin
      // passes every variadic argument on the stack).  Reject a single wide
      // multi-slot stack blob (likely one by-value struct argument, not a
      // variadic tail).
      if (CI.IsIndirect && VariadicOnStack && FoundFP.empty() &&
          !IndirectSretSetup) {
        const int RegPrefix = static_cast<int>(IntPart.size());
        const int StackCnt = static_cast<int>(StackPart.size());
        if (RegPrefix > 0 && StackCnt > 0 &&
            RegPrefix < static_cast<int>(IntParamRegs.size())) {
          bool WideBlob = false;
          if (StackCnt == 1) {
            for (int K = 0; K < MaxArgs; ++K)
              if (FoundMask[K] && FromStackScan[K] &&
                  Found[K].Size > TRI.PointerSize)
                WideBlob = true;
          }
          if (!WideBlob)
            CI.VarArgFixedCount = RegPrefix;
        }
      }

      // The dedicated indirect-result buffer is the callee's last parameter
      // (detectIndirectResultParam). Direct callees state the contract;
      // unknown indirect calls require frame-derived storage in that register.
      if (HasResultPointer) {
        // A tail jump can hand a callee its own caller's output area with
        // no instruction mentioning X8. Only a direct contract demands it.
        // The scan above must have reached entry without an intervening
        // call, definition, unproved join or exceptional predecessor.
        if (DirectSret && IsTailJump && ResultReachesEntry &&
            TheArch == Arch::AArch64 && Func.CC == CallingConv::ARM_AAPCS &&
            Func.CompleteLiftCoverage && !Func.SkippedSSA &&
            Func.UnsafeIndirectBranchAddresses.empty() &&
            !Func.ExactRegisterParameters && !Func.SourceParametersBound &&
            !Func.SourceTypeHint && !Func.IsVariadic && Img &&
            !Op.SourceCallHint && !Op.IntegerCallSignature &&
            !Op.ScalarCallSignature && !isGoCode(*Img, Func.Entry) &&
            llvm::none_of(Func.Params, [&](const MedVar &P) {
              return P.RegOff == TRI.indirectResultReg();
            })) {
          MedVar &P = ForwardedResult.emplace();
          P.Kind = MedVar::Param;
          P.Id = -1;
          P.TheArch = TheArch;
          P.RegOff = TRI.indirectResultReg();
          P.Size = TRI.PointerSize;
          CI.Args.push_back(P);
        } else {
          // Keep the position even when the required storage is unknown.
          CI.Args.push_back(ResultPointer.Size ? ResultPointer
                                               : MedVar::makeUnspecified(
                                                     TRI.PointerSize, TheArch));
        }
        // Go's R8 is its ninth integer argument, no result storage.
        CI.IndirectResultArgument = !Img || !isGoCode(*Img, Func.Entry);
      }

      // regparm(3) does not apply to the variadic cb_print. The
      // same receiver and format proof now consumes only stack words;
      // no register gets inserted ahead of those words.
      if (KernelRegparm && CI.IsIndirect && Func.Name == "print_bpf_insn" &&
          !HeaderVariadic && !PrototypeArguments && !CI.SourceCalleeType &&
          CI.IntegerRegisterArgCount == 0 && CI.FloatingRegisterArgCount == 0 &&
          CI.StackArgumentSlotBytes == 4 && CI.Args.size() >= 3 &&
          CI.StackArgumentOffsets.size() == CI.Args.size()) {
        size_t I = 0;
        while (I < CI.Args.size() && CI.Args[I].Size == 4 &&
               CI.StackArgumentOffsets[I] == int64_t(4 * I))
          ++I;
        if (I == CI.Args.size())
          CallbackWords = bpfPrinterArity(*Img, Func, Blk, Op, CI.Args, 0,
                                          StackDeltas, RelocationSymbols);
      }
      if (CallbackWords) {
        // cb_print(void *private_data, const char *format, ...).
        CI.SourceCalleeType = NdType::makeFunc(
            NdType::makeVoid(),
            {NdType::makePtr(NdType::makeVoid()),
             NdType::makePtr(NdType::makeInt(1, true))},
            types::CallingConvention::Unspecified, /*Variadic=*/true);
        CI.VarArgFixedCount = 2;
      } else if (EFIRuntime && IntPartSlots.size() >= 2 &&
                 IntPartSlots[1] == 1) {
        // The second operand names the firmware service. It is not a
        // printf format; keep the argument suffix of each individual call.
        CI.SourceCalleeType = NdType::makeFunc(
            NdType::makeInt(8, false),
            {NdType::makePtr(), NdType::makePtr(NdType::makeInt(1, true))},
            types::CallingConvention::Unspecified, /*Variadic=*/true);
        CI.VarArgFixedCount = 2;
      } else if (FormatPrefix &&
                 IntPartSlots.size() >= static_cast<size_t>(FormatPrefix) &&
                 IntPartSlots[FormatPrefix - 1] == FormatPrefix - 1) {
        // A printf prefix is a declaration even when the format itself
        // is dynamic. Unlike panic and the warning helpers, printk returns int.
        const auto Text = NdType::makePtr(NdType::makeInt(1, true));
        std::vector<TypeRef> Params;
        Params.reserve(FormatPrefix);
        if (DeviceLog) {
          Params.push_back(NdType::makePtr(NdType::makeNamedRecord("device")));
        } else if (FormatPrefix == 2) {
          // binder_debug(int mask, const char *format, ...).
          Params.push_back(NdType::makeInt(4, true));
        } else if (FormatPrefix > 2) {
          Params.push_back(Text);
          Params.push_back(NdType::makeInt(4, true));
          if (FormatPrefix == 4)
            Params.push_back(NdType::makeInt(4, false));
        }
        Params.push_back(Text);
        CI.SourceCalleeType = NdType::makeFunc(
            Printk ? NdType::makeInt(4, true) : NdType::makeVoid(),
            std::move(Params), types::CallingConvention::Unspecified,
            /*Variadic=*/true);
        CI.VarArgFixedCount = FormatPrefix;
      } else if (HeaderVariadic)
        CI.VarArgFixedCount = VariadicFrom;
      else if (SummarizedVariadicVectors)
        CI.VarArgFixedCount = Op.CalleeVariadicRegisterFrom;
      else if (DarwinVarArgBase >= 0)
        CI.VarArgFixedCount = DarwinVarArgBase;
      // A variadic routine of the image whose save area says how many named
      // register parameters it has takes the rest variadically, which a
      // declaration of it where it is not emitted keeps: one made from a
      // call's own arguments would cut another call's.  Every register of a
      // routine that takes its vector ones (System V) is a parameter.
      else if (OpenVariadicArity && NamedRegisters() > 0 &&
               NamedRegisters() < NumIntParamRegs &&
               !(VectorArgumentCallees &&
                 VectorArgumentCallees->count(VariadicEntry)))
        CI.VarArgFixedCount = NamedRegisters();
      // The named prefix is a call contract on every platform, even where
      // unnamed values continue in independent register banks. Retain it for
      // the source emitters; it does not determine the tail's types or arity.
      if (CI.VarArgFixedCount < 0 && !PatchedCallee && !PrototypeArguments &&
          (IsDirectImport || IsIndirectImport))
        if (const unsigned Fixed = libc::varArgFixedCount(CI.TargetName, LibC))
          CI.VarArgFixedCount = static_cast<int>(Fixed);
      if (Op.X87ArgumentInput && Op.X87ArgumentInput < Op.NumInputs)
        CI.Args.push_back(Op.Inputs[Op.X87ArgumentInput]);
      if (HasPositionalScalar)
        projectPositionalScalars(CI, Op, TRI, FPParamRegs, IntPartSlots,
                                 StackPartOffsets, Blk, DefSites);
      if (!CI.IsIndirect && !IsRelocExtern && CalleeFPScalarBytes)
        if (auto It = CalleeFPScalarBytes->find(FPEntry);
            It != CalleeFPScalarBytes->end()) {
          CI.ArgReadBytes.assign(CI.Args.size(), 0);
          for (size_t I = 0; I < CI.Args.size(); ++I) {
            const auto &Arg = CI.Args[I];
            std::optional<uint64_t> Register;
            if (Arg.Kind == MedVar::Reg || Arg.Kind == MedVar::Param)
              Register = Arg.RegOff;
            // The scalar width belongs to the callee's carrier position,
            // including when the value is a temporary or is unavailable.
            if (CI.IntegerRegisterArgCount >= 0 &&
                I >= static_cast<size_t>(CI.IntegerRegisterArgCount)) {
              const size_t FP = I - CI.IntegerRegisterArgCount;
              if (FP < static_cast<size_t>(CI.FloatingRegisterArgCount) &&
                  FP < FPRegs.size())
                Register = FPRegs[FP];
            }
            if (Register)
              if (auto Lane = It->second.find(*Register);
                  Lane != It->second.end() && Lane->second <= Arg.Size)
                CI.ArgReadBytes[I] = Lane->second;
          }
        }
      // In AAPCS64 the upper half of an int argument is unspecified.
      // Require the complete positional cover: a missing carrier must
      // not shift the format's conversions onto adjacent registers.
      if (LogTypes && FoundFP.empty() && CI.VarArgFixedCount == FormatPrefix &&
          CI.Args.size() == FormatPrefix + LogTypes->size() &&
          IntPartSlots.size() ==
              std::min(CI.Args.size(), IntParamRegs.size()) &&
          IntPartSlots.back() + 1 == static_cast<int>(IntPartSlots.size()) &&
          CI.Args.size() == IntPartSlots.size() + StackPart.size() &&
          (StackPart.empty() ||
           (CI.StackArgumentOffsets.size() == StackPart.size() &&
            CI.StackArgumentOffsets.back() ==
                static_cast<int64_t>(StackPart.size() - 1) *
                    IntegerLayout.SlotBytes))) {
        for (size_t J = 0; J != LogTypes->size(); ++J) {
          const auto &Type = (*LogTypes)[J];
          const size_t I = FormatPrefix + J;
          if (Type->Kind == NdTypeKind::Int && Type->Size == 4 &&
              CI.Args[I].Size > Type->Size) {
            if (CI.ArgReadBytes.size() < CI.Args.size())
              CI.ArgReadBytes.resize(CI.Args.size());
            CI.ArgReadBytes[I] = Type->Size;
          }
        }
      }
      // A formatted call's inputs are every argument it passes, in the
      // source's order (MedOp::ExactArguments), a floating one as the scalar
      // in its vector register's low lane, which the routine's conversion
      // reads alone (MedOp::ExactFloatInputs).  An import takes exactly
      // those, as HighIR passes them; the scan above, which keeps a vector
      // register whole, still finds the registers this function passes on.
      // A local definition normally takes what its own parameters do.
      const bool ExactFormat =
          IsDirectImport || IsIndirectImport || IsRelocExtern;
      if (Op.ExactArguments && ExactFormat) {
        CI.StackArgumentsCounted = true;
        CI.Args.assign(Op.Inputs.begin() + 1, Op.Inputs.begin() + Op.NumInputs);
        CI.ArgReadBytes.clear();
        CI.IntegerRegisterArgCount = -1;
        CI.FloatingRegisterArgCount = -1;
        CI.StackArgumentOffsets.clear();
        CI.StackArgumentSlotBytes = 0;
      }
      // The argument list and result are separate facts. A literal can
      // determine every operand without a header. Publish the declared
      // prefix too, so an omitted logger never borrows a machine-word
      // result or the first caller's arity from a fallback declaration.
      if (Logger && CI.Args.size() >= Logger->FixedCount) {
        CI.VarArgFixedCount = Logger->FixedCount;
        if (KernelRegparm && Logger->FixedCount == 2 && CI.Args.size() == 3 &&
            !CI.Args[1].isConst() &&
            Img->statedFunctionNameAt(CI.TargetAddr) == "trace_seq_printf")
          bindStackedTraceString(*Img, Func, Blk, CI.Args, BlockIds,
                                 StackDeltas);
        if (!CI.SourceCalleeType)
          CI.SourceCalleeType =
              x86LinuxLoggerType(*Logger, Img->getPointerSize());
        // A fixed context pointer pushed as an immediate can share its
        // object with a static key. Keep the two uses in the same image
        // coordinates. A scalar prefix or an unnamed word proves nothing.
        if (KernelRegparm && !Img->IsRelocatable)
          for (unsigned I = 0; I < Logger->formatIndex(); ++I) {
            auto &V = CI.Args[I];
            if (!V.isConst() || !V.ConstVal || V.Size != 4 ||
                V.Provenance != ConstantAddressProvenance::Unknown ||
                x86LinuxLoggerParameter(*Logger, I, 4)->Kind != NdTypeKind::Ptr)
              continue;
            const auto *S = Img->findSymbolAt(V.ConstVal);
            if (S && S->Size && !S->IsFunc && !S->IsSection &&
                !S->IsBoundaryGuess && S->Origin == NameOrigin::Stated &&
                Img->isDataAddress(V.ConstVal))
              V.Provenance = ConstantAddressProvenance::DataAddress;
          }
      }
      if (TheArch == Arch::X86 && Fmt == BinaryFormat::COFF && CI.IsIndirect &&
          !IsIndirectImport && !IsTailJump && HaveCallSpDelta &&
          Func.FrameSize > 0 && CallSpDelta == -Func.FrameSize &&
          CallLaneOps.empty()) {
        settleI386StackAddressCall(Ctx, CI);
        // A register call can reload a private word just above the
        // outgoing area. Once every argument up to it is accounted for,
        // a second stack scan must not append the target as an argument.
        constexpr int64_t Word = sizeof(uint32_t);
        if (TargetSlot && OI && Blk.Ops[OI - 1].Addr != Op.Addr &&
            !CI.ArgumentsFromPrototype && !CI.StackArgumentsCounted &&
            !CI.SourceCalleeType && CI.VarArgFixedCount < 0 &&
            CI.IntegerRegisterArgCount == 0 &&
            CI.FloatingRegisterArgCount == 0 &&
            CI.StackArgumentSlotBytes == Word && !CI.Args.empty() &&
            CI.StackArgumentOffsets.size() == CI.Args.size() &&
            *TargetSlot - CallSpDelta == int64_t(CI.Args.size()) * Word) {
          bool Complete = true;
          for (const auto &[K, Arg] : llvm::enumerate(CI.Args))
            Complete &= Arg.Size == Word &&
                        CI.StackArgumentOffsets[K] == int64_t(K) * Word;
          if (Complete)
            CI.StackAddressSetup = true;
        }
      }
      RecordCall();
    }
  }

  // Materialize the deferred wide-store lane splits: insert each call's
  // SUBBYTES ops just before it (highest index first so lower positions stay
  // valid) and shift the recorded index of that call and every later one.
  for (auto &Blk : Func.Blocks) {
    std::vector<LaneInsert *> Here;
    for (auto &P : Pending)
      if (P.BlockId == Blk.Id)
        Here.push_back(&P);
    std::sort(Here.begin(), Here.end(),
              [](const LaneInsert *A, const LaneInsert *B) {
                return A->BeforeOpIdx > B->BeforeOpIdx;
              });
    for (auto *P : Here) {
      Blk.Ops.insert(Blk.Ops.begin() + P->BeforeOpIdx, P->Ops.begin(),
                     P->Ops.end());
      int Delta = static_cast<int>(P->Ops.size());
      for (auto &CI : Func.CallInfos)
        if (CI.BlockId == Blk.Id && CI.OpIdx >= P->BeforeOpIdx)
          CI.OpIdx += Delta;
    }
  }

  if (KernelRegparm)
    retainI386RegisterArgumentSaves(Func);

  // Surface tail-call-forwarded incoming stack arguments as parameters so the
  // function receives them and forwards them on.  Each slot index is the
  // argument position; appended after existing parameters (a register parameter
  // promoted below is inserted at the front, keeping positions aligned).  Done
  // before the register promotion so the final order is reg params then stack
  // params.
  const auto ordinaryParameterEnd = [&]() {
    return Func.ConsumesX87Argument
               ? llvm::find_if(Func.Params,
                               [&](const MedVar &P) {
                                 return TRI.isX87StackReg(P.RegOff);
                               })
               : Func.Params.end();
  };
  if (!PromoteStackParams.empty()) {
    std::set<int> ExistingStack;
    for (const auto &P : Func.Params)
      if (P.RegOff == kNoParamReg && P.Kind == MedVar::Param)
        ExistingStack.insert(P.Id);
    for (int K : PromoteStackParams) {
      if (ExistingStack.count(K))
        continue;
      MedVar P;
      P.Kind = MedVar::Param;
      P.Id = K;
      P.RegOff = kNoParamReg;
      P.Size = DefaultIntegerLayout.SlotBytes;
      P.TheArch = TheArch;
      Func.Params.insert(ordinaryParameterEnd(), P);
    }
  }

  // A private i386 entry can have a sparse physical order: the regparm
  // words read locally, then nonstandard inputs, optionally including
  // the inherited EBP. The nonstandard suffix always stays last.
  // A word forwarded untouched can first become visible at call binding.
  // Merge only those proved words, without filling unused EAX/EDX slots.
  auto &EntryOrder = Func.IntegerArgumentRegisters;
  // On x86-64 a C prologue can load stack formals through a volatile
  // register before the first inline asm. A proved cold edge is not a SysV
  // call: give observed scratch inputs a private position before the
  // inherited slots. Keep their SSA identities and the slots' byte offsets.
  if (ColdX64 && !Func.ExactRegisterParameters && !Func.SourceParametersBound &&
      !Func.SourceTypeHint && !Func.StackArgumentsOnly && !Func.IsVariadic &&
      Func.MaxRegisterArguments < 0 && EntryOrder.empty() &&
      PromoteOrder.empty() &&
      llvm::any_of(
          Func.Params,
          [](const MedVar &P) {
            return P.RegOff == kNoParamReg && P.Id >= 0;
          })) {
    const auto Inputs = x86LinuxEntryRegisters(*Img, Func);
    for (uint64_t Reg : {x86reg::RAX, x86reg::R10, x86reg::R11}) {
      auto It = llvm::find_if(
          Inputs, [Reg](const MedVar &V) { return V.RegOff == Reg; });
      if (It == Inputs.end() || (It->Size != 4 && It->Size != 8) ||
          llvm::any_of(llvm::make_range(std::next(It), Inputs.end()),
                       [Reg](const MedVar &V) { return V.RegOff == Reg; }))
        continue;
      if (EntryOrder.empty()) {
        if (x86LinuxColdFrame(*Img, Func).value_or(0) <= 0)
          break;
        EntryOrder.assign(DefaultIntegerLayout.Registers.begin(),
                          DefaultIntegerLayout.Registers.end());
      }
      EntryOrder.push_back(Reg);
      auto V = *It;
      V.Kind = MedVar::Param;
      PromoteParams.insert_or_assign(Reg, V);
    }
  }
  // The generated C prologue can reuse a preserved register for a
  // stacked argument before any inline asm executes. A continuation
  // with an inherited frame already has a private input order. Use
  // the same observed entry words as the two writers, including a
  // pushed word reloaded through a temporary by a fixed signature.
  const bool InheritedRegparm =
      ColdPart && MayForwardRegparm && !EntryOrder.empty() &&
      EntryOrder.back() == x86reg::RBP && Func.MaxRegisterArguments < 0;
  if (InheritedRegparm)
    for (auto V : x86LinuxEntryRegisters(*Img, Func))
      if (V.Size == TRI.PointerSize &&
          llvm::is_contained(
              med_calling_conv_detail::i386NonstandardArgumentRegisters(),
              V.RegOff)) {
        V.Kind = MedVar::Param;
        PromoteParams.insert_or_assign(V.RegOff, V);
      }
  if (KernelRegparm && !PromoteParams.empty() && !EntryOrder.empty() &&
      (EntryOrder.back() == x86reg::RBP ||
       llvm::is_contained(
           med_calling_conv_detail::i386NonstandardArgumentRegisters(),
           EntryOrder.back())) &&
      !Func.ExactRegisterParameters && !Func.SourceParametersBound &&
      !Func.StackArgumentsOnly && Func.MaxRegisterArguments < 0) {
    size_t Pos = 0;
    const auto Merge = [&](llvm::ArrayRef<uint64_t> Order) {
      for (uint64_t Reg : Order) {
        if (EntryOrder[Pos] == Reg) {
          ++Pos;
        } else if (PromoteParams.count(Reg)) {
          EntryOrder.insert(EntryOrder.begin() + Pos, Reg);
          ++Pos;
        }
      }
    };
    Merge(Convention->AlternateRegisterOrder);
    if (InheritedRegparm)
      Merge(med_calling_conv_detail::i386NonstandardArgumentRegisters());
  }

  // The parameters below are numbered in this function's own register
  // order, or, for a forwarder without one, in that of the call it forwards
  // registers to: a forwarder of a function with its own order takes its
  // parameters in that order.
  IntegerLayout = DefaultIntegerLayout;
  if (!Func.IntegerArgumentRegisters.empty())
    IntegerLayout.Registers = Func.IntegerArgumentRegisters;
  else if (!PromoteOrder.empty())
    IntegerLayout.Registers = PromoteOrder;
  IntParamRegs = IntegerLayout.Registers;

  // A struct return field this function passes through unchanged holds the
  // argument its caller passed in that register: `struct dd f(double a,
  // double b){return (struct dd){a, b};}` is a lone `ret`.  Surface it as a
  // forwarder's parameter, with each FP argument register before it (the
  // integer promotion below fills its own gaps), so the return reads the
  // argument and its callers pass it rather than an uninitialised register.
  for (const MedReturnReg &Field : Func.MultiReturn) {
    if (!returnsArgumentUnchanged(Func, Field, TRI, Fmt))
      continue;
    MedVar LiveIn;
    LiveIn.Kind = MedVar::Reg;
    LiveIn.SSAVer = 0;
    LiveIn.TheArch = TheArch;
    if (!Field.IsFP) {
      if (regToIntArgIdx(Field.RegOff) < 0)
        continue;
      LiveIn.RegOff = Field.RegOff;
      LiveIn.Size = static_cast<uint16_t>(TRI.PointerSize);
      PromoteParams.emplace(Field.RegOff, LiveIn);
      continue;
    }
    const unsigned Index = *argumentRegisterIndex(TRI, Fmt, Field.RegOff, true);
    for (unsigned K = 0; K <= Index && K < FPParamRegs.size(); ++K) {
      LiveIn.RegOff = FPParamRegs[K];
      LiveIn.Size = Field.Size;
      PromoteFPParams.emplace(static_cast<int>(K), LiveIn);
    }
  }

  // Surface forwarded incoming registers as parameters.  A pure forwarder
  // `f(a){return g(a);}` never reads its argument register (it flows straight
  // into the call), so detectCc's live-in scan misses it and Func.Params lacks
  // it.  The live-in fallback above recovered exactly those registers into
  // PromoteParams; add only missing register parameters.  A forwarder can
  // already have a lower-index parameter (B5B4 has x0) while higher-index
  // arguments (x1/x2) remain implicit live-ins.
  if (!PromoteParams.empty() && !Func.ExactRegisterParameters) {
    std::set<int> ExistingIntArgs;
    for (const auto &P : Func.Params)
      if (P.RegOff != kNoParamReg)
        if (int ArgIdx = regToIntArgIdx(P.RegOff); ArgIdx >= 0)
          ExistingIntArgs.insert(ArgIdx);
    // A register outside the order carries no argument of this function,
    // nor one past the registers its metadata bounds it to
    // (MedFunc::MaxRegisterArguments).
    int MaxPromoted = -1;
    for (const auto &Promoted : PromoteParams)
      MaxPromoted = std::max(MaxPromoted, regToIntArgIdx(Promoted.first));
    if (Func.MaxRegisterArguments >= 0)
      MaxPromoted = std::min(MaxPromoted, Func.MaxRegisterArguments - 1);
    for (int I = 0;
         I <= MaxPromoted && I < static_cast<int>(IntParamRegs.size()); ++I) {
      if (ExistingIntArgs.count(I))
        continue;
      MedVar P;
      P.Kind = MedVar::Param;
      P.Id = -1;
      P.TheArch = TheArch;
      if (auto It = PromoteParams.find(IntParamRegs[I]);
          It != PromoteParams.end()) {
        P.RegOff = It->second.RegOff;
        if ((KernelRegparm || ColdX64) && It->second.Kind == MedVar::Param)
          P.Id = It->second.Id;
        P.Size = It->second.Size > 0 ? It->second.Size
                                     : static_cast<uint16_t>(TRI.PointerSize);
      } else {
        P.RegOff = IntParamRegs[I];
        P.Size = TRI.FullRegWidth;
      }
      auto InsertAt = Func.Params.begin();
      while (InsertAt != Func.Params.end()) {
        if (InsertAt->RegOff == kNoParamReg)
          break;
        const int ExistingIdx = regToIntArgIdx(InsertAt->RegOff);
        if (ExistingIdx < 0 || ExistingIdx >= I)
          break;
        ++InsertAt;
      }
      const int InsertIndex =
          static_cast<int>(std::distance(Func.Params.begin(), InsertAt));
      Func.Params.insert(InsertAt, P);
      for (auto &Home : Func.MutableStackParamHomes)
        if (Home.first >= InsertIndex)
          ++Home.first;
      ExistingIntArgs.insert(I);
    }
    // Its callers pass them in the order of the call they reach, and the
    // register parameters it already had take their places in that order
    // (a fastcall-looking ECX, EDX beside a forwarded GCC EAX).
    if (Func.IntegerArgumentRegisters.empty() && !PromoteOrder.empty() &&
        !llvm::equal(PromoteOrder, DefaultIntegerLayout.Registers)) {
      Func.IntegerArgumentRegisters = PromoteOrder;
      auto RegisterEnd = std::find_if(
          Func.Params.begin(), Func.Params.end(), [&](const MedVar &P) {
            return P.RegOff == kNoParamReg || regToIntArgIdx(P.RegOff) < 0;
          });
      std::stable_sort(Func.Params.begin(), RegisterEnd,
                       [&](const MedVar &A, const MedVar &B) {
                         return regToIntArgIdx(A.RegOff) <
                                regToIntArgIdx(B.RegOff);
                       });
    }
  }

  // Surface forwarded incoming FP/vector registers as parameters (the FP dual
  // of the integer promotion above): a pure forwarder `double f(double
  // a){return g(a);}` reads d0 only by passing it into the tail call, so
  // detectXMMParams misses it.  Append after the integer parameters (AAPCS /
  // SysV order: integer register class first, then the FP register class),
  // skipping any FP register already recovered as a parameter.
  if (!PromoteFPParams.empty()) {
    std::set<uint64_t> ExistingFP;
    for (const auto &P : Func.Params)
      if (P.RegOff != kNoParamReg)
        for (uint64_t FR : FPParamRegs)
          if (P.RegOff == FR) {
            ExistingFP.insert(P.RegOff);
            break;
          }
    std::vector<MedVar> FPParams;
    for (const auto &[K, V] : PromoteFPParams) {
      (void)K;
      if (ExistingFP.count(V.RegOff)) {
        for (auto &P : Func.Params)
          if (P.RegOff == V.RegOff)
            P.Size = std::max(P.Size, V.Size);
        continue;
      }
      MedVar P;
      P.Kind = MedVar::Param;
      P.Id = -1;
      P.RegOff = V.RegOff;
      P.Size = V.Size > 0 ? V.Size : 8;
      P.TheArch = TheArch;
      FPParams.push_back(P);
    }
    Func.Params.insert(ordinaryParameterEnd(), FPParams.begin(),
                       FPParams.end());
  }

  // X8 is not part of either argument bank and always comes last.
  if (ForwardedResult)
    Func.Params.push_back(*ForwardedResult);

  // Rewire a pure FP-returning forwarder's tail call: its result + the RETURN
  // that consumes it are on the integer return register (CFGBuilder::
  // rewriteAsTailCall hard-codes it), but the callee returns its value in the
  // FP return register.  Move both to the FP return register so the emitter
  // returns the real FP result instead of the stale incoming FP-arg register
  // left in V0/XMM0.  Done after argument recovery so the FP live-in fallback
  // above still sees the call's result register as undefined.  (Func.ReturnType
  // was already set to floating point by the Pipeline forwarder pass.)
  if (ForwarderFPRetSize) {
    for (auto &Blk : Func.Blocks) {
      if (Blk.Id != ForwarderFPRetBlk)
        continue;
      for (size_t I = 0; I < Blk.Ops.size(); ++I) {
        auto &O = Blk.Ops[I];
        if ((O.Opcode != NdOp::CALL && O.Opcode != NdOp::INDIR_CALL) ||
            O.Addr != ForwarderFPRetCallAddr || O.Output.Kind != MedVar::Reg)
          continue;
        O.Output.RegOff = TRI.FPReturnReg;
        // The logical result is a scalar float/double, but AArch64 and x86-64
        // model the physical FP return register as its full vector width.  Keep
        // that canonical width so return-value selection does not prefer an
        // older pre-call Q0/XMM0 write merely because it is wider.
        O.Output.Size = TRI.isVectorReg(TRI.FPReturnReg)
                            ? (TRI.FPABIRegWidth != 0
                                   ? TRI.FPABIRegWidth
                                   : static_cast<uint16_t>(TRI.VecRegStride))
                            : ForwarderFPRetSize;
        // The RETURN reads what the call defines.  That is no longer the
        // value the integer register named where the call's result was
        // already moved to the one the caller's SSA holds for the register
        // (promoteFloatCallResult).
        if (I + 1 < Blk.Ops.size() && Blk.Ops[I + 1].Opcode == NdOp::RETURN &&
            Blk.Ops[I + 1].NumInputs >= 1 &&
            Blk.Ops[I + 1].Inputs[0].Kind == MedVar::Reg) {
          Blk.Ops[I + 1].Inputs[0] = O.Output;
          Blk.Ops[I + 1].Inputs[0].Size = ForwarderFPRetSize;
        }
        break;
      }
      break;
    }
  }
  // Call arguments become explicit only during this pass. A parameter
  // inferred from a narrow local read must still carry every incoming byte
  // forwarded to a callee. Reuse the same value-flow width proof as the
  // initial parameter scan, including real truncations and redefinitions.
  bool WidenedIntegerParameter = false;
  if (!Func.SourceParametersBound && !Func.CallInfos.empty())
    for (auto &Parameter : Func.Params)
      if (Parameter.Size < TRI.FullRegWidth &&
          IntegerLayout.registerIndex(Parameter.RegOff) >= 0) {
        const auto Width = med_calling_conv_detail::findFirstUseSize(
            Func, Parameter.RegOff, TRI);
        if (Width > Parameter.Size) {
          Parameter.Size = Width;
          WidenedIntegerParameter = true;
        }
      }
  // i386 kernel entries are also projected without a named prototype.
  // Flattening a record that did not fit after EAX or EAX:EDX must
  // not move its first stack words into the unused registers. Recheck
  // after forwarding, which can expose a previously unused register.
  // Never override a declaration or a private, sparse register order.
  if (KernelRegparm && !Func.ExactRegisterParameters &&
      !Func.SourceParametersBound && !Func.SourceTypeHint && !ColdPart &&
      Img->LoadsAtLinkAddress && Img->X86LinuxSites) {
    Func.I386Regparm.reset();
    const llvm::ArrayRef<MedVar> Params(Func.Params);
    if (!Func.IsVariadic && Params.size() >= 4 &&
        Params.front().RegOff == x86reg::RAX) {
      const unsigned Prefix = Params[1].RegOff == x86reg::RDX ? 2 : 1;
      if (llvm::all_of(Params.drop_front(Prefix), [](const MedVar &P) {
            return P.RegOff == kNoParamReg && P.Size == 4;
          }))
        Func.I386Regparm = Prefix;
    }
  }
  if (!Func.SourceParametersBound &&
      (BoundFPResult || !PromoteFPParams.empty() || WidenedIntegerParameter))
    inferMedTypes(Func, TheArch, CalleeFPReturnSize);
}

void med_calling_conv_detail::bindOmittedPrintWords(
    const BinaryImage &Image, std::vector<MedFunc> &Funcs,
    llvm::ArrayRef<MedFunc> Omitted) {
  if (Image.Arch == Arch::X64 && !Omitted.empty())
    bindWin64PrintWords(Image, Funcs, Omitted);
  if (Image.Arch != Arch::ARM || Image.abiFormat() != BinaryFormat::COFF ||
      Omitted.empty())
    return;
  const auto Wrappers = armPrintfForwarders(Omitted, Image);
  bindForwardedPrintWords(Funcs, Image,
                          armOptionalPrintWords(Omitted, Image, Wrappers));
}

void med_calling_conv_detail::boundSourcePrintCalls(
    const BinaryImage &Image, std::vector<MedFunc> &Funcs) {
  if (Image.Arch == Arch::X64) {
    bindWin64PrintWords(Image, Funcs, Funcs);
    boundWin64WidePrintCalls(Image, Funcs);
  }
  if (Image.Arch == Arch::ARM)
    boundARMPrintCalls(Funcs, Image);
}

/// An x64 low-byte or low-word write keeps the rest of its entry word.
/// On the proven single path, the slice and merge can precede a jump
/// to the call block. Check both definitions and remember exactly which
/// operations account for the partial write.
static const MedVar *
tailWordSource(const MedFunc &F, const MedBlock &Tail, size_t Before,
               const MedVar &Arg, llvm::SmallVectorImpl<const MedOp *> &Parts) {
  if (Arg.Kind != MedVar::Temp)
    return &Arg;
  struct Definition {
    const MedBlock *Block;
    size_t Index;
    const MedOp &op() const { return Block->Ops[Index]; }
  };
  const auto Find = [&](const MedVar &V,
                        NdOp Code) -> std::optional<Definition> {
    if (V.Kind != MedVar::Temp)
      return std::nullopt;
    std::optional<Definition> Def;
    for (const auto &Block : F.Blocks) {
      if (llvm::any_of(Block.Phis,
                       [&](const auto &Phi) { return Phi.Output == V; }))
        return std::nullopt;
      for (auto [I, Op] : llvm::enumerate(Block.Ops)) {
        if (Op.Output != V)
          continue;
        if (Def || Op.Output.Size != V.Size || Op.Opcode != Code ||
            !medScalarByteProjectionIsValid(Op))
          return std::nullopt;
        Def = Definition{&Block, I};
      }
    }
    return Def;
  };
  const auto Merge = Find(Arg, NdOp::CONCAT);
  if (!Merge || (Merge->Block == &Tail && Merge->Index >= Before))
    return nullptr;
  const auto &Low = Merge->op().Inputs[1];
  if (!Low.isConst() || (Low.Size != 1 && Low.Size != 2))
    return nullptr;
  const auto High = Find(Merge->op().Inputs[0], NdOp::SUBBYTES);
  if (!High || High->Block != Merge->Block || High->Index >= Merge->Index ||
      High->op().Inputs[1].ConstVal != Low.Size ||
      High->op().Inputs[0].Size != Arg.Size)
    return nullptr;
  Parts.push_back(&High->op());
  Parts.push_back(&Merge->op());
  return &High->op().Inputs[0];
}

void finalizeVariadicCallees(std::vector<MedFunc> &Funcs, Arch TheArch,
                             BinaryFormat Fmt, llvm::ArrayRef<Export> Exports,
                             const BinaryImage *Img,
                             const std::map<va_t, va_t> *ArgumentSources) {
  const auto &TRI = getTargetRegInfo(TheArch);
  // Darwin AArch64 passes EVERY variadic argument on the stack (no register
  // save area, no register-passed overflow): the callee's va_start points its
  // overflow pointer straight at the incoming-stack arguments and the va_arg
  // walk reads them in place.  This pass promotes a direct call's overflow
  // varargs to trailing fixed parameters; on Darwin LLVM then places them in
  // x1, x2, ... (fixed params before the `...` go in registers) and the callee
  // SPILLS those registers over the very stack slots the caller placed the
  // varargs in.  That is self-consistent for a function called ONLY directly
  // (every call site is co-rewritten to pass the overflow in registers), but is
  // NOT the real Darwin ABI -- so a variadic function whose ADDRESS IS TAKEN
  // (callable through a function pointer) breaks at the indirect call site,
  // which must follow the real ABI and passes every vararg on the stack.  For
  // an address-taken Darwin AArch64 variadic callee, skip the promotion: the
  // natural per-function recovery already yields the correct `(fixed.., ...)`
  // stack-vararg shape (the va_arg walk reads the incoming stack directly),
  // consistent for both direct and indirect calls.  Direct-only variadic
  // callees keep the promotion.
  std::set<va_t> AddressTakenVariadic;
  const CallArgumentConvention *Convention =
      callArgumentConvention(TheArch, Fmt);
  if (Convention && Convention->VariadicArgumentsOnStack) {
    // Clients can obtain an exported entry through dyld even when every use
    // of its address within this image is a direct call.
    for (const auto &Export : Exports)
      AddressTakenVariadic.insert(Export.Addr);
    std::set<va_t> FuncEntries;
    for (const auto &MF : Funcs)
      FuncEntries.insert(MF.Entry);
    for (const auto &MF : Funcs)
      for (const auto &Blk : MF.Blocks)
        for (const auto &O : Blk.Ops)
          for (uint8_t I = 0; I < O.NumInputs; ++I)
            if (O.Inputs[I].isConst() &&
                FuncEntries.count(O.Inputs[I].ConstVal)) {
              // A direct call names its target as Inputs[0]; any OTHER use of a
              // function's entry address as a constant takes its address.
              const bool IsDirectCallTarget = O.Opcode == NdOp::CALL && I == 0;
              if (!IsDirectCallTarget)
                AddressTakenVariadic.insert(O.Inputs[I].ConstVal);
            }
  }
  // Group direct calls by the routine providing their argument layout.
  // A PLT call can supply the widest stack tail even when no instruction
  // calls the body directly. Leave indirect and prototyped imports alone.
  // A physical tail bridge forwards the native register bank and stack.
  // There is no va_list frame to fill: promoting its longest call would
  // add spurious writes past the end of every shorter caller's arguments.
  std::map<va_t, std::vector<MedCallInfo *>> Calls;
  for (const auto &Callee : Funcs)
    if (Callee.IsVariadic && !Callee.NativeIntegerVaList &&
        !Callee.AArch64SVEContextRestore && !isX86LinuxXenBridge(Img, Callee) &&
        !AddressTakenVariadic.count(Callee.Entry))
      Calls.try_emplace(Callee.Entry);
  if (Calls.empty())
    return;
  for (auto &MF : Funcs)
    for (auto &CI : MF.CallInfos) {
      if (CI.IsIndirect)
        continue;
      va_t Entry = CI.TargetAddr;
      if (Img && !CI.ArgumentsFromPrototype && !CI.SourceCallHint)
        if (auto Local = importOwnRoutine(*Img, ArgumentSources, Entry))
          Entry = *Local;
      if (auto It = Calls.find(Entry); It != Calls.end())
        It->second.push_back(&CI);
    }
  // A Win64 variadic suffix may start at a direct jump. That entry does
  // not home the words: the target does. Size its tail from calls of the
  // entry itself before the target sees the jump as one of its calls.
  const auto Forward = [&](MedFunc &F) -> MedCallInfo * {
    if (TheArch != Arch::X64 || Fmt != BinaryFormat::COFF ||
        F.VariadicFirstRegister <= 0 || F.SourceTypeHint ||
        F.CallInfos.size() != 1)
      return nullptr;
    MedCallInfo &CI = F.CallInfos.front();
    const auto *Last = detail::variadicTailBlock<MedBlock>(
        F.Blocks, F.Entry, [](const MedVar &V) { return V.ConstVal; });
    if (!Last)
      return nullptr;
    if (llvm::any_of(F.Blocks,
                     [](const MedBlock &B) { return B.isRuntimeEntry(); }))
      return nullptr;
    const MedBlock &Block = *Last;
    const auto Registers = TRI.integerArgumentLayout(Fmt).Registers;
    if (static_cast<size_t>(F.VariadicFirstRegister) >= Registers.size() ||
        CI.IsIndirect || CI.ArgumentsFromPrototype || CI.SourceCallHint ||
        CI.BlockId != Block.Id || CI.OpIdx < 0 ||
        static_cast<size_t>(CI.OpIdx) >= Block.Ops.size() ||
        CI.TargetAddr == F.Entry || !Calls.count(CI.TargetAddr) ||
        CI.Args.size() != Registers.size() ||
        F.Params.size() != Registers.size() ||
        llvm::any_of(
            Block.Ops, [](const MedOp &O) { return O.Opcode == NdOp::STORE; }))
      return nullptr;
    const auto &Op = Block.Ops[CI.OpIdx];
    if (!Op.IsTailCall || Op.Opcode != NdOp::CALL || !Op.NumInputs ||
        !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != CI.TargetAddr)
      return nullptr;
    llvm::SmallVector<const MedOp *> Parts;
    for (size_t I = F.VariadicFirstRegister; I < Registers.size(); ++I) {
      const auto *Arg = tailWordSource(F, Block, CI.OpIdx, CI.Args[I], Parts);
      const auto &Param = F.Params[I];
      if (!Arg || Param.Kind != MedVar::Param || Param.RegOff != Registers[I] ||
          (Arg->Kind != MedVar::Reg && Arg->Kind != MedVar::Param) ||
          Param.Size != TRI.PointerSize || Arg->Size != Param.Size ||
          Arg->RegOff != Param.RegOff || Arg->Id != Param.Id ||
          Arg->SSAVer != Param.SSAVer)
        return nullptr;
      // SSA can still name the register seeded by the entry copy.
      if (Arg->Kind == MedVar::Reg &&
          !isEntryLiveInValue(F, *Arg, Param.RegOff))
        return nullptr;
    }
    for (const auto &B : F.Blocks) {
      if (&B == Last)
        continue;
      for (const auto &Setup : llvm::ArrayRef(B.Ops).drop_back())
        if (!detail::isVariadicTailSetup(Setup.Opcode) &&
            !llvm::is_contained(Parts, &Setup))
          return nullptr;
    }
    return &CI;
  };
  using EntryCall = std::pair<MedFunc *, MedCallInfo *>;
  std::vector<EntryCall> Ordered;
  std::map<va_t, EntryCall> Pending;
  detail::VariadicTailPaths Paths;
  for (auto &F : Funcs) {
    const auto It = Calls.find(F.Entry);
    if (It == Calls.end() || It->second.empty())
      continue;
    if (auto *Jump = Forward(F)) {
      Pending.try_emplace(F.Entry, &F, Jump);
      Paths.addJump(F.Entry, Jump->TargetAddr);
    } else {
      Ordered.emplace_back(&F, nullptr);
      if (TheArch == Arch::X64 && Fmt == BinaryFormat::COFF)
        Paths.addPrologue(F.Entry, F.VariadicFirstRegister);
    }
  }
  // Resolve the suffix outwards but size each entry from its callers
  // inwards. Otherwise padding can precede the words of an outer jump.
  if (!Pending.empty()) {
    std::vector<EntryCall> Jumps;
    Paths.visit([&](va_t Entry, va_t, int First) {
      const auto It = Pending.find(Entry);
      if (It == Pending.end() ||
          It->second.first->VariadicFirstRegister != First)
        return false;
      Jumps.push_back(It->second);
      Pending.erase(It);
      return true;
    });
    Ordered.insert(Ordered.begin(), Jumps.rbegin(), Jumps.rend());
    // Cycles and inconsistent register suffixes have no forwarding proof.
    for (const auto &[Entry, Call] : Pending)
      Ordered.emplace_back(Call.first, nullptr);
  }
  for (auto [Function, Tail] : Ordered) {
    auto &Callee = *Function;
    const auto It = Calls.find(Callee.Entry);

    // The fixed-argument prefix already recovered before this pass.  On the
    // register ABIs a variadic prologue spills the whole parameter-register
    // file, recovered as ordinary register parameters; on i386 cdecl there is
    // no register save area, so the fixed prefix is the named *stack*
    // parameters (e.g. the format count) recovered by detectCdeclStackParams.
    // Every call's argument list is [fixed args .. overflow stack args], so the
    // count past this prefix is the overflow-argument count.
    int RegParamCount = 0;
    int MaxId = 0;
    const auto CalleeIntParamRegs = TRI.integerArgumentLayout(Fmt).Registers;
    // A System V variadic function also takes its vector argument
    // registers as parameters, which a call passes after the integer ones.
    for (const auto &P : Callee.Params) {
      if (P.RegOff != kNoParamReg &&
          (std::find(CalleeIntParamRegs.begin(), CalleeIntParamRegs.end(),
                     P.RegOff) != CalleeIntParamRegs.end() ||
           (Callee.takesVectorArgumentRegisters() &&
            TRI.isFPArgReg(P.RegOff, Fmt))))
        ++RegParamCount;
      if (P.Id > MaxId)
        MaxId = P.Id;
    }
    // i386 has no parameter registers: the named stack parameters are the fixed
    // prefix, so count them all (RegParamCount would be 0 and over-count the
    // overflow, declaring one too many trailing parameters).  On Darwin AArch64
    // a function with more than 8 named integer args also has NAMED stack
    // params before the overflow (VariadicFixedStackArgs, recovered by
    // detectCc); they are part of the fixed prefix, not varargs.
    const int FixedPrefix = Convention && Convention->StackOnlyVariadicCallees
                                ? static_cast<int>(Callee.Params.size())
                                : RegParamCount + Callee.VariadicFixedStackArgs;

    int K = 0;
    for (const auto *CI : It->second)
      K = std::max(K, static_cast<int>(CI->Args.size()) - FixedPrefix);
    // Every vararg fit in registers: the save area suffices.  On i386 every
    // caller passed the named parameters at most.
    if (K <= 0 && !(Convention && Convention->StackOnlyVariadicCallees))
      continue;

    if (K > limits::kMaxCallArgs)
      K = limits::kMaxCallArgs;

    // One trailing parameter per overflow word. The va_arg walk reads
    // memory and needs spills in the headroom. A jump passes the words
    // directly to the function that owns those spills.
    for (int I = 0; I < K; ++I) {
      MedVar P;
      P.Kind = MedVar::Param;
      P.Id = ++MaxId;
      P.RegOff = kNoParamReg;
      P.Size = static_cast<uint16_t>(TRI.PointerSize);
      P.TheArch = TheArch;
      Callee.Params.push_back(P);
      if (Tail)
        Tail->Args.push_back(P);
    }
    if (!Tail)
      Callee.VariadicOverflowCount = K;

    // Pad every call to the callee's now-fixed arity so the non-variadic
    // declaration and each call agree (a shorter caller zero-fills the unread
    // trailing overflow slots).
    const int Arity = FixedPrefix + K;
    for (auto *CI : It->second)
      while (static_cast<int>(CI->Args.size()) < Arity)
        CI->Args.push_back(
            MedVar::makeConst(0, static_cast<uint16_t>(TRI.PointerSize)));
  }
}

} // namespace neverd
