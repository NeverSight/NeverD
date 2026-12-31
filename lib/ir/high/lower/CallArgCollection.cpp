//===- CallArgCollection.cpp - Call argument collection
//--------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Collects function call arguments by scanning backward from the call site
/// for register writes and stack stores that match the target ABI.  Shared
/// register/live-in recovery lives here; ISA stack-argument quirks live in
/// CallArgCollectionX86.cpp, CallArgCollectionARM.cpp, and
/// CallArgCollectionAArch64.cpp.
///
//===----------------------------------------------------------------------===//

#include "../../med/abi/AArch64/CallOutputWords.h"
#include "CallArgCollectionDetail.h"
#include "HighEntryStackOffsets.h"
#include "VariadicStackArguments.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedGoResults.h"
#include "neverd/ir/med/ReadUnknownArgument.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/FunctionNames.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

namespace {

bool isAddressAddOp(const neverd::MedOp &Op) {
  if (Op.Opcode != neverd::NdOp::INT_ADD || Op.NumInputs < 2)
    return false;
  return Op.Inputs[0].isConst() != Op.Inputs[1].isConst();
}

} // namespace

namespace neverd {

namespace call_args_detail {

extern const CallArgPolicy Win64CallArgPolicy;
extern const CallArgPolicy I386CallArgPolicy;

const CallArgPolicy *callArgPolicy(Arch A, BinaryFormat F) {
  static constexpr const CallArgPolicy *Policies[] = {&Win64CallArgPolicy,
                                                      &I386CallArgPolicy};
  // An entry for the image's own format wins over one for every format.
  for (BinaryFormat Wanted : {F, BinaryFormat::Unknown})
    for (const CallArgPolicy *P : Policies)
      if (P->TheArch == A && P->Format == Wanted)
        return P;
  return nullptr;
}

void collectSpilledStackArgs(const CallArgScan &Scan,
                             std::vector<ExprPtr> &Found) {
  const TargetRegInfo &TRI = *Scan.TRI;
  const int64_t SlotBytes = static_cast<int64_t>(TRI.PointerSize);
  const BinaryFormat Format =
      Scan.Image ? Scan.Image->abiFormat() : BinaryFormat::Unknown;
  const bool Reserved =
      Scan.Convention && Scan.Convention->ReservedOutgoingArea;
  const auto Layout = TRI.integerArgumentLayout(Format);

  const bool GoCode = Scan.Image && Scan.Function &&
                      isGoCode(*Scan.Image, Scan.Function->Entry);
  auto preserved = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg &&
           isCallPreservedReg(TRI, Format, GoCode, V.RegOff, V.Size);
  };

  // Whether the word at that distance from the stack pointer at the
  // function's entry is one of its own.
  const auto IsOwn = [&](int64_t FromEntry) {
    return Scan.OwnPlaces && Scan.OwnPlaces->anyIn(FromEntry, SlotBytes);
  };

  // Written slots of a reserved outgoing area (call-time offset, address) so
  // a slot left unwritten between two written ones can still be read
  // afterwards.
  std::vector<std::pair<int64_t, MedVar>> StoredSlots;
  auto considerStore = [&](const std::vector<MedOp> &Ops, int J) {
    const MedOp &Prev = Ops[static_cast<size_t>(J)];
    if (Prev.Opcode != NdOp::STORE || Prev.NumInputs < 2 ||
        Prev.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        (Scan.IsPcRootedStore && Scan.IsPcRootedStore(Prev)))
      return;
    MedVar Stored = Prev.Inputs[1];
    // An unbound incoming callee-save spill (SSA 0) is a prologue save.
    // A recovered parameter or a computed length parked in ESI/RDI can be
    // a real outgoing stack argument (for example, at [rsp+0x20]).
    if (preserved(Stored) && Stored.SSAVer == 0 &&
        !isIncomingRegisterParameter(Scan.Function, Stored))
      return;
    if (!Scan.ResolveWindow && Stored.Kind == MedVar::Reg) {
      for (int K = J - 1; K >= 0; --K) {
        const MedOp &Def = Ops[static_cast<size_t>(K)];
        if (endsCallSetup(Def) && !preserved(Stored))
          break;
        if (Def.Output.Kind != MedVar::Reg || Def.Output.Size == 0 ||
            Def.Output.RegOff != Stored.RegOff)
          continue;
        if (Def.Opcode == NdOp::COPY && Def.NumInputs >= 1)
          Stored = Def.Inputs[0];
        else
          Stored = Def.Output;
        break;
      }
    }

    // The incoming value of a scratch register that carries no argument is
    // undefined: storing it, as an alignment `push rax` does, passes nothing.
    if (Scan.Function && holdsUndefinedIncomingScratch(
                             *Scan.Function, Scan.TheArch, Format, Stored))
      return;
    // Nor does an indirect call take a prologue's save of a register's
    // incoming value (`push {r4, r6, r7, lr}` above the outgoing area).
    if (Scan.Indirect &&
        isIncomingRegisterSave(TRI, Format, Stored, Scan.Function))
      return;
    // Nor the results an earlier Go call left in the frame
    // (storeGoStackCallResults): no callee says it reads their words.
    if (Scan.Indirect && storesGoStackCallResult(Ops, static_cast<size_t>(J)))
      return;

    const MedVar &AddrVar = Prev.Inputs[0];
    // A store below the stack pointer the call is made with was popped
    // again before it, as the get-PC push is: no argument.
    const std::optional<int64_t> Above =
        Scan.CallStackOffsetOf ? Scan.CallStackOffsetOf(AddrVar) : std::nullopt;
    if (Above && *Above < 0)
      return;
    // Nor is one in the caller's frame: the home a register was entered with
    // lies as far above the call as this function's own frame is large.  A
    // call made on the stack the function was entered with has no such frame.
    const std::optional<int64_t> FromEntry = Reserved && Scan.EntryOffsetOf
                                                 ? Scan.EntryOffsetOf(AddrVar)
                                                 : std::nullopt;
    if (FromEntry && *FromEntry >= 0 && !Scan.TailJump &&
        Scan.CallStackEntryOffset.value_or(-1) < 0)
      return;
    // The slot is as far above that stack pointer as the store is, whichever
    // pointer into the frame the store goes through.
    int64_t StackOff = Reserved ? Above.value_or(-1) : -1;

    if (StackOff < 0 && AddrVar.Kind == MedVar::Reg &&
        AddrVar.RegOff == Scan.SpRegOff)
      StackOff = 0;

    if (StackOff < 0 && !AddrVar.isConst()) {
      for (int K = J - 1; K >= 0; --K) {
        const MedOp &DefOp = Ops[static_cast<size_t>(K)];
        if (DefOp.Output.Id != AddrVar.Id ||
            DefOp.Output.SSAVer != AddrVar.SSAVer)
          continue;
        if (DefOp.Opcode == NdOp::INT_ADD && DefOp.NumInputs >= 2) {
          bool HasSP = false;
          int64_t ConstOff = -1;
          for (uint8_t KI = 0; KI < DefOp.NumInputs; ++KI) {
            if (DefOp.Inputs[KI].Kind == MedVar::Reg &&
                DefOp.Inputs[KI].RegOff == Scan.SpRegOff)
              HasSP = true;
            if (DefOp.Inputs[KI].isConst())
              ConstOff = static_cast<int64_t>(DefOp.Inputs[KI].ConstVal);
          }
          if (HasSP && ConstOff >= 0)
            StackOff = ConstOff;
        }
        break;
      }
    }

    // An `r11 = rsp` frame addresses the outgoing area from the entry stack.
    if (StackOff < 0 && FromEntry)
      StackOff = *FromEntry + Scan.FrameSize;

    // A tail jump leaves on the entry stack: a stored slot is the callee's
    // argument at its entry offset, whatever stack pointer the store used.
    if (Scan.TailJump) {
      std::optional<int64_t> Entry =
          Scan.EntryOffsetOf ? Scan.EntryOffsetOf(AddrVar) : std::nullopt;
      const int64_t ReturnAddress =
          Layout.EntryStackBase - Layout.CallStackBase;
      if (!Entry || *Entry < ReturnAddress)
        return;
      StackOff = *Entry - ReturnAddress;
    }

    if (StackOff < 0 || SlotBytes == 0)
      return;
    int ArgPos = -1;
    if (Reserved) {
      if (StackOff < Layout.CallStackBase)
        return;
      const int64_t SlotOff = StackOff - Layout.CallStackBase;
      if (SlotOff % SlotBytes != 0)
        return;
      ArgPos = static_cast<int>(Layout.Registers.size()) +
               static_cast<int>(SlotOff / SlotBytes);
      // A local can reuse the outgoing area between calls. A callee's
      // stack-argument summary still requires its latest stored value,
      // even when this function read or took the slot's address earlier.
      // Without that summary, a read-back slot remains a local. A tail
      // jump may pass its own incoming arguments after reading them.
      if (ArgPos >= Scan.CalleeStackArgs && !Scan.TailJump &&
          IsOwn(FromEntry.value_or(StackOff - Scan.FrameSize)))
        return;
    } else {
      if (StackOff >= Scan.MaxArgs * SlotBytes || StackOff % SlotBytes != 0)
        return;
      ArgPos = Scan.FirstStackSlot + static_cast<int>(StackOff / SlotBytes);
    }
    if (ArgPos < 0 || ArgPos >= Scan.MaxArgs || Found[ArgPos])
      return;
    if (Reserved)
      StoredSlots.push_back({StackOff, AddrVar});
    if (Scan.ResolveWindow) {
      if (ExprPtr E = Scan.ResolveWindow(Prev.Inputs[1], Ops, J - 1))
        if (E->Kind != ExprKind::Undef) {
          Found[ArgPos] = std::move(E);
          return;
        }
    }
    for (int Peel = 0;
         Peel < ::neverd::limits::ir::kCallArgCollectionConsiderStorePeelLimit;
         ++Peel) {
      ExprPtr E = Scan.ToExpr(Stored);
      if (E && E->Kind != ExprKind::Undef) {
        Found[ArgPos] = std::move(E);
        return;
      }
      if (Stored.Kind != MedVar::Reg)
        return;
      bool Progress = false;
      for (int K = J - 1; K >= 0; --K) {
        const MedOp &Def = Ops[static_cast<size_t>(K)];
        if (endsCallSetup(Def) && !preserved(Stored))
          break;
        const bool SameSsa =
            Def.Output.Id == Stored.Id && Def.Output.SSAVer == Stored.SSAVer;
        const bool SameReg = Def.Output.Kind == MedVar::Reg &&
                             Def.Output.Size > 0 &&
                             Def.Output.RegOff == Stored.RegOff;
        if (!SameSsa && !SameReg)
          continue;
        if (Def.NumInputs >= 1 && Def.Inputs[0].Kind == MedVar::Reg)
          Stored = Def.Inputs[0];
        else if (Def.Opcode == NdOp::COPY && Def.NumInputs >= 1)
          Stored = Def.Inputs[0];
        else
          Stored = Def.Output;
        Progress = true;
        break;
      }
      if (!Progress)
        return;
    }
  };

  auto scanWindow = [&](const std::vector<MedOp> &Ops, int Before,
                        int WindowFloor) {
    for (int J = Before; J >= WindowFloor; --J) {
      const MedOp &Prev = Ops[static_cast<size_t>(J)];
      if (endsCallSetup(Prev))
        break;
      // HighIR has no MedCallInfo on the ordinary decompile path. Match the
      // MedABI scan's call boundary, but do not attach stores from an older
      // reserved outgoing area to this call. An SP-to-SP copy may only cross
      // the scan boundary when it copies the currently reaching SP value;
      // restoring an older SP version changes the outgoing area again.
      if (Reserved && Prev.Output.Kind == MedVar::Reg &&
          Prev.Output.Size != 0 && Prev.Output.RegOff == Scan.SpRegOff) {
        const bool SpCopy = Prev.Opcode == NdOp::COPY && Prev.NumInputs >= 1 &&
                            Prev.Inputs[0].Kind == MedVar::Reg &&
                            Prev.Inputs[0].RegOff == Scan.SpRegOff &&
                            Prev.Inputs[0].Size == Prev.Output.Size;
        bool SameSpBase = SpCopy && isNoopRegisterCopy(Prev);
        if (SpCopy && !SameSpBase)
          for (int K = J - 1; K >= WindowFloor; --K) {
            const MedOp &Def = Ops[static_cast<size_t>(K)];
            if (endsCallSetup(Def))
              break;
            if (Def.Output.Kind != MedVar::Reg || Def.Output.Size == 0 ||
                Def.Output.RegOff != Scan.SpRegOff)
              continue;
            SameSpBase = Def.Output.Id == Prev.Inputs[0].Id &&
                         Def.Output.SSAVer == Prev.Inputs[0].SSAVer &&
                         Def.Output.Size == Prev.Inputs[0].Size;
            break;
          }
        if (!SameSpBase)
          break;
      }
      considerStore(Ops, J);
    }
  };

  const int StoreScanStart =
      Reserved
          ? 0
          : std::max(0, static_cast<int>(Scan.CallIdx) - Scan.StoreScanWindow);
  scanWindow(*Scan.Ops, static_cast<int>(Scan.CallIdx) - 1, StoreScanStart);
  for (const auto &W : Scan.ExtraWindows)
    if (W.Ops)
      scanWindow(*W.Ops, W.Before, 0);

  // A reserved slot the caller did not write between two it did is still an
  // argument: the callee reads whatever the slot holds.  Read it through the
  // address of a written neighbour rather than dropping later arguments.
  // Where nothing says how many the callee reads, a slot no way to the call
  // stores to ends them, and so does one the function uses itself: what lies
  // behind it are this function's own locals.
  if (!Reserved || StoredSlots.empty())
    return;
  const int FirstStackArg = static_cast<int>(Layout.Registers.size());
  int Last = -1;
  for (int K = FirstStackArg; K < Scan.MaxArgs; ++K)
    if (Found[K])
      Last = K;
  const auto &[BaseOff, BaseAddr] = StoredSlots.front();
  for (int K = FirstStackArg; K < Last; ++K) {
    if (Found[K])
      continue;
    const int64_t Off =
        Layout.CallStackBase + int64_t(K - FirstStackArg) * SlotBytes;
    if (K >= Scan.CalleeStackArgs && !Scan.TailJump &&
        (IsOwn(Off + Scan.CallStackEntryOffset.value_or(-Scan.FrameSize)) ||
         (Scan.StoredOnSomeWay && !Scan.StoredOnSomeWay(Off)))) {
      std::fill(Found.begin() + K, Found.end(), nullptr);
      return;
    }
    ExprPtr Address = HighExpr::makeBinop(
        NdOp::INT_ADD, Scan.ToExpr(BaseAddr),
        HighExpr::makeConst(static_cast<uint64_t>(Off - BaseOff),
                            TRI.PointerSize));
    Found[K] = HighExpr::makeLoad(std::move(Address),
                                  NdType::makeInt(TRI.PointerSize));
  }
}

void collectFullBankStackArgs(const CallArgScan &Scan,
                              std::vector<ExprPtr> &Found) {
  const BinaryFormat Format =
      Scan.Image ? Scan.Image->abiFormat() : BinaryFormat::Unknown;
  if (Scan.FirstStackSlot !=
      static_cast<int>(Scan.TRI->integerParamRegs(Format).size())) {
    collectSpilledStackArgs(Scan, Found);
    return;
  }
  CallArgScan FullBank = Scan;
  FullBank.StoreScanWindow = limits::kFullBankCallArgStoreScanWindow;
  collectSpilledStackArgs(FullBank, Found);
}

void takePredecessorRegisters(CallArgContext &C, const MedBlock &Pred,
                              std::vector<std::optional<MedVar>> &FoundSource) {
  std::vector<ExprPtr> &Found = C.Found;
  forEachSetupWrite(Pred, [&](const MedOp &Prev, int J) {
    const int ArgIdx = C.IntegerSlot(Prev.Output.RegOff);
    if (ArgIdx < 0 || ArgIdx >= C.MaxArgs || Found[ArgIdx])
      return;
    if (Prev.Opcode == NdOp::COPY && Prev.NumInputs >= 1) {
      FoundSource[ArgIdx] = Prev.Inputs[0];
      Found[ArgIdx] = C.FromWindowValue(Prev.Inputs[0], Pred.Ops, J - 1);
    } else {
      FoundSource[ArgIdx] = Prev.Output;
      Found[ArgIdx] = C.OpToExpr(Prev);
    }
    if (!Found[ArgIdx] || Found[ArgIdx]->Kind == ExprKind::Undef)
      Found[ArgIdx] = C.FromWindowValue(Prev.Output, Pred.Ops, J - 1);
  });
}

} // namespace call_args_detail

int MedToHighConverter::forwardedParameterCount(
    size_t CallIdx, const std::vector<MedOp> &Ops,
    llvm::ArrayRef<uint64_t> ParamRegs) const {
  if (!Image || !CurMed || CurMed->SkippedSSA || CallIdx >= Ops.size())
    return 0;
  const CallArgumentConvention *Convention =
      callArgumentConvention(TargetArch, Image->abiFormat());
  if (Convention && Convention->ArgumentsFromCallSetup)
    return 0;
  const MedOp &Call = Ops[CallIdx];
  if (Call.Opcode != NdOp::CALL || Call.NumInputs < 1 ||
      !Call.Inputs[0].isConst() || Call.CalleeRegisterArgs >= 0 ||
      Call.SourceCallHint || Call.IntegerCallSignature ||
      Call.ScalarCallSignature)
    return 0;
  if (!Call.IsTailCall) {
    if (TargetArch != Arch::X64 || !Image->isELF() || CurMed->Params.empty() ||
        !CurMed->CallInfos.empty() ||
        !call_args_detail::unboundRegisterCall(Call) ||
        !Image->findImportStubAt(Call.Inputs[0].ConstVal))
      return 0;
    ParamRegs = ParamRegs.take_front(detail::protectedArgumentPrefix(
        *registerWalks(), Call.Inputs[0].ConstVal, ParamRegs));
    if (ParamRegs.empty())
      return 0;
  }
  // No summary, binding or declaration says what the callee reads, and the
  // C library's tables do not know its name.
  const va_t Target = Call.Inputs[0].ConstVal;
  if (PrototypeArgumentCallees && PrototypeArgumentCallees->count(Target))
    return 0;
  const std::string Import = importCalleeName(*Image, Target);
  if (Import.empty())
    return 0;
  const std::string Name =
      cNameOfStatedName(Import, Image->Format, Image->Arch).str();
  if (libc::libcPrototype(Name, Image->abiFormat()) ||
      libc::isKnownFunction(Name))
    return 0;
  int Count = 0;
  while (Count < static_cast<int>(ParamRegs.size()) &&
         llvm::any_of(
             CurMed->Params,
             [&](const MedVar &Parameter) {
               return Parameter.RegOff == ParamRegs[Count];
             }))
    ++Count;
  return Count;
}

unsigned MedToHighConverter::importFixedArgCount(size_t CallIdx,
                                                 const std::vector<MedOp> &Ops,
                                                 va_t ResolvedSlot) const {
  if (!Image || CallIdx >= Ops.size())
    return 0;
  const MedOp &Call = Ops[CallIdx];
  if ((Call.Opcode != NdOp::CALL && Call.Opcode != NdOp::INDIR_CALL) ||
      Call.SourceCallHint || Call.NumInputs < 1)
    return 0;
  const va_t Key =
      Call.Inputs[0].isConst() ? Call.Inputs[0].ConstVal : ResolvedSlot;
  // One whose prototype the user declares reads what its summary counts.
  if (Key && PrototypeArgumentCallees && PrototypeArgumentCallees->count(Key))
    return static_cast<unsigned>(std::max<int>(0, Call.CalleeRegisterArgs));
  const std::string Import = Key ? importCalleeName(*Image, Key) : "";
  if (Import.empty())
    return 0;
  // A Mach-O bind names the symbol; a PE import entry is the C name.
  const std::string Name =
      cNameOfStatedName(Import, Image->Format, Image->Arch).str();
  if (const libc::LibCPrototype *Prototype =
          libc::libcPrototype(Name, Image->abiFormat()))
    return llvm::any_of(
               llvm::ArrayRef(Prototype->Params.data(), Prototype->ParamCount),
               libc::isFloatingType)
               ? 0
               : Prototype->ParamCount;
  // The name rules fit the C library's own routines, not another library's
  // `g_printf(fmt, ...)`.
  if (!libc::isKnownFunction(Name))
    return 0;
  if (const unsigned Fixed =
          libc::varArgFixedCount(Name, libc::libcVariantOf(*Image)))
    return Fixed;
  const unsigned WordBytes = getTargetRegInfo(Image->Arch).PointerSize;
  const auto Arity =
      importNamesAreCNames(Image->Format)
          ? libc::libcArity(Name, libc::libcVariantOf(*Image), WordBytes)
          : libc::libcArityForSymbol(Name, libc::libcVariantOf(*Image),
                                     WordBytes);
  return Arity && Arity->FpArgs == 0 && Arity->IntArgs > 0
             ? static_cast<unsigned>(Arity->IntArgs)
             : 0;
}

ExprPtr
MedToHighConverter::sourceRecordFromWords(const SourceParameterTypeHint &P,
                                          llvm::ArrayRef<MedVar> Inputs) {
  const bool Little = archLittleEndian(TargetArch);
  const unsigned Slot = P.Components.front().ValueBytes;
  llvm::SmallVector<ExprPtr, 4> Words;
  for (const auto &Input : Inputs)
    Words.push_back(medvarToExpr(Input));
  std::vector<ExprPtr> Fields;
  for (const auto &Member : sourceValueMembers(P.Type)) {
    ExprPtr Bits;
    unsigned Copied = 0;
    while (Copied < Member.Type->Size) {
      const unsigned Offset = Member.ByteOffset + Copied;
      const unsigned Index = Offset / Slot;
      const unsigned InWord = Offset % Slot;
      const unsigned Width = P.Components[Index].ValueBytes;
      const unsigned Count =
          std::min<unsigned>(Member.Type->Size - Copied, Width - InWord);
      const unsigned At = Little ? InWord : Width - InWord - Count;
      auto Part = sourceBitSlice(Words[Index], At, Count);
      if (Bits) {
        Bits = Little ? HighExpr::makeBinop(NdOp::CONCAT, Part, Bits)
                      : HighExpr::makeBinop(NdOp::CONCAT, Bits, Part);
        Bits->Type = NdType::makeInt(Copied + Count, false);
      } else {
        Bits = std::move(Part);
      }
      Copied += Count;
    }
    Fields.push_back(HighExpr::makeBitCast(std::move(Bits), Member.Type));
  }
  return HighExpr::makeRecord(P.Type, std::move(Fields));
}

bool MedToHighConverter::hasDenseIntegerCallStack(const MedCallInfo &Info,
                                                  size_t Operands) const {
  if (!Info.ArgumentsFromPrototype || Info.StackArgumentOffsets.empty() ||
      !Image || Info.Args.size() != Operands ||
      Info.FloatingRegisterArgCount != 0)
    return false;
  const auto Physical = getTargetRegInfo(TargetArch)
                            .sourceIntegerArgumentLayout(Image->abiFormat());
  if (!Physical.SlotBytes ||
      Physical.SlotBytes != Info.StackArgumentSlotBytes ||
      Info.IntegerRegisterArgCount !=
          static_cast<int>(Physical.Registers.size()) ||
      Operands != Physical.Registers.size() + Info.StackArgumentOffsets.size())
    return false;
  for (size_t I = 0; I < Info.StackArgumentOffsets.size(); ++I)
    if (Info.StackArgumentOffsets[I] !=
        static_cast<int64_t>(I * Physical.SlotBytes))
      return false;
  return true;
}

std::vector<ExprPtr>
MedToHighConverter::collectCallArgs(const MedBlock &CurBlock, size_t CallIdx,
                                    va_t ResolvedSlot) {
  const auto &Ops = CurBlock.Ops;
  if (auto Registration = collectRegistrationCallArgs(CurBlock, CallIdx))
    return std::move(*Registration);
  // The integer argument register at RegOff as this call reads it, where a
  // call that may change the register ends a path back from it.
  auto ReachingAtCall = [&](uint64_t RegOff, MedVar &Out,
                            bool ParameterAtEntry = false) {
    return CurMed &&
           detail::reachingRegisterAtCall(
               *CurMed, CurBlock, CallIdx, RegOff, getTargetRegInfo(TargetArch),
               Image ? Image->abiFormat() : BinaryFormat::Unknown, Out,
               ParameterAtEntry, registerWalks());
  };
  // A value this function sets: a constant, a parameter, or a definition
  // other than a register's incoming value.  A join is set when every value
  // reaching it is: a loop's running value is, but not one whose entry edge
  // brings the register's incoming value.
  auto JoinOf = [&](const MedVar &Arg) -> const PhiNode * {
    return uniqueMedPhi(Arg);
  };
  // Nor does what earlier calls left in the register on every path
  // (ValuesLeftByCalls), though the register carries a parameter on entry.
  auto LeftByCall = [&](const MedVar &LiveIn, uint64_t RegOff) {
    if (!CurMed)
      return false;
    if (LeftByCallsFor != CurMed) {
      LeftByCalls.emplace(*CurMed);
      LeftByCallsFor = CurMed;
    }
    return LeftByCalls->containsForRegister(LiveIn, RegOff);
  };
  auto ParameterRegister = [&](const MedVar &Arg) {
    return Arg.Kind == MedVar::Reg && CurMed &&
           llvm::any_of(CurMed->Params, [&](const MedVar &P) {
             return P.RegOff == Arg.RegOff;
           });
  };
  VarKeySet JoinsSeen;
  std::function<bool(const MedVar &)> SetInFunction =
      [&](const MedVar &Arg) -> bool {
    if (Arg.isConst() || Arg.Kind == MedVar::Param)
      return true;
    if (PhiOutputVars.count(varKey(Arg))) {
      if (!JoinsSeen.insert(varKey(Arg)).second)
        return true;
      const PhiNode *Join = JoinOf(Arg);
      return !Join || llvm::all_of(Join->Args, [&](const auto &Incoming) {
        // A register's version zero reaching its own join is the value it
        // holds at entry; any other version is the loop around again.
        if (varKey(Incoming.second) == varKey(Arg))
          return Arg.Kind != MedVar::Reg || Arg.SSAVer != 0 ||
                 ParameterRegister(Arg);
        return SetInFunction(Incoming.second);
      });
    }
    if (const MedOp *Def = uniqueMedDefinition(Arg);
        Def && !(Def->Opcode == NdOp::COPY && Def->NumInputs >= 1 &&
                 Def->Inputs[0] == Def->Output))
      return true;
    // Parameter identity belongs to the entry value. A subsequent call
    // kill can use that same register without defining a new argument.
    return ParameterRegister(Arg) && !LeftByCall(Arg, Arg.RegOff);
  };

  if (CallIdx < Ops.size() && Ops[CallIdx].IntegerCallSignature) {
    const auto &Call = Ops[CallIdx];
    if (!hasBoundIntegerCallArguments(Call))
      throw std::runtime_error("An integer header call lost its operands");
    std::vector<ExprPtr> Arguments;
    for (unsigned I = 1; I < Call.NumInputs; ++I) {
      ExprPtr Value = medvarToExpr(Call.Inputs[I]);
      const auto Bytes = Call.IntegerCallSignature->Parameters[I - 1].Bytes;
      if (!Value || !Value->Type || Value->Type->Size < Bytes)
        throw std::runtime_error("An integer header argument is incomplete");
      if (Value->Type->Size > Bytes) {
        Value = HighExpr::makeBinop(NdOp::SUBBYTES, Value,
                                    HighExpr::makeConst(0, 4));
        Value->Type = NdType::makeInt(Bytes, false);
      }
      Arguments.push_back(std::move(Value));
    }
    return Arguments;
  }

  if (CallIdx < Ops.size() && Ops[CallIdx].ScalarCallSignature) {
    const auto &Call = Ops[CallIdx];
    const auto &Signature = *Call.ScalarCallSignature;
    if (!boundFloatingCallArguments(Call, TargetArch,
                                    Image ? Image->abiFormat()
                                          : BinaryFormat::Unknown))
      throw std::runtime_error(
          "A mixed header call lost its complete operands");
    std::vector<ExprPtr> Arguments;
    for (unsigned I = 1; I < Call.NumInputs; ++I) {
      const auto &Parameter = Signature.Scalars[I - 1];
      ExprPtr Value = medvarToExpr(Call.Inputs[I]);
      if (!Value || !Value->Type || Value->Type->Size < Parameter.Bytes)
        throw std::runtime_error("A mixed header argument is incomplete");
      if (Value->Type->Size > Parameter.Bytes) {
        Value = HighExpr::makeBinop(NdOp::SUBBYTES, Value,
                                    HighExpr::makeConst(0, 4));
        Value->Type = NdType::makeInt(Parameter.Bytes, false);
      }
      if (Parameter.Floating != (Value->Type->Kind == NdTypeKind::Float))
        Value = HighExpr::makeBitCast(
            Value, Parameter.Floating
                       ? NdType::makeFloat(Parameter.Bytes)
                       : NdType::makeInt(Parameter.Bytes, false));
      Arguments.push_back(std::move(Value));
    }
    return Arguments;
  }

  // A call whose inputs are every argument it passes (a formatted call)
  // passes exactly those: a floating one as its bits' value, an integer one
  // that carries an address as that address.
  if (CallIdx < Ops.size() && Ops[CallIdx].ExactArguments) {
    const MedOp &Call = Ops[CallIdx];
    const auto PointerBytes = getTargetRegInfo(TargetArch).PointerSize;
    std::vector<ExprPtr> Exact;
    for (unsigned I = 1; I < Call.NumInputs; ++I) {
      ExprPtr Value = medvarToExpr(Call.Inputs[I]);
      if (Value && Value->Type && ((Call.ExactFloatInputs >> (I - 1)) & 1)) {
        Value =
            HighExpr::makeBitCast(Value, NdType::makeFloat(Value->Type->Size));
      } else if (Value && Value->Type && Value->Type->Kind == NdTypeKind::Int &&
                 ((Call.ExactPointerInputs >> (I - 1)) & 1)) {
        auto Address = std::make_shared<HighExpr>();
        Address->Kind = ExprKind::Cast;
        Address->Type = Address->CastTo = NdType::makePtr(NdType::makeVoid());
        // A variadic position has no formal conversion to narrow an
        // address back to the target's pointer-sized ABI slot.
        Address->Type->Size = PointerBytes;
        Address->Operands.push_back(std::move(Value));
        Value = std::move(Address);
      }
      Exact.push_back(std::move(Value));
    }
    return Exact;
  }
  std::vector<ExprPtr> Hinted;
  if (CallIdx < Ops.size() && Ops[CallIdx].SourceCallHint) {
    const auto &Call = Ops[CallIdx];
    const auto &Signature = Call.SourceCallHint->Signature;
    const auto Bindings = sourceABIParameters(Signature);
    const bool ResultStorage =
        sourceCallRetainsResultStorage(*Call.SourceCallHint);
    if (ResultStorage && !Signature.MIPSRecords) {
      if (Call.NumInputs != Bindings.size() + 2)
        return {};
      for (unsigned I = 1; I < Call.NumInputs; ++I)
        Hinted.push_back(medvarToExpr(Call.Inputs[I]));
      return Hinted;
    }
    const size_t Count = Signature.HasExplicitABI ? Bindings.size()
                                                  : Signature.Parameters.size();
    const bool HasComponents =
        std::any_of(Signature.Parameters.begin(), Signature.Parameters.end(),
                    [](const auto &P) { return !P.Components.empty(); });
    if ((!Signature.HasExplicitABI && HasComponents) ||
        Count > static_cast<size_t>(limits::kMaxBoundSourceCallArgs) ||
        Call.NumInputs != Count + 1 + unsigned(ResultStorage))
      return {};
    {
      Hinted.reserve(Count);
      size_t Index = 0;
      for (const auto &P : Signature.Parameters) {
        if (P.Components.empty()) {
          Hinted.push_back(medvarToExpr(Call.Inputs[++Index]));
        } else if (Signature.MIPSRecords && mips::isSplitRecordScalar(P)) {
          auto First = medvarToExpr(Call.Inputs[++Index]);
          auto Second = medvarToExpr(Call.Inputs[++Index]);
          if (archLittleEndian(TargetArch))
            std::swap(First, Second);
          auto Bits = HighExpr::makeBinop(NdOp::CONCAT, std::move(First),
                                          std::move(Second));
          Bits->Type = NdType::makeInt(8, false);
          Hinted.push_back(HighExpr::makeBitCast(std::move(Bits), P.Type));
        } else if (Signature.MIPSRecords &&
                   mips::usesIntegerRecordWords(TargetArch, P)) {
          Hinted.push_back(sourceRecordFromWords(
              P, llvm::ArrayRef(Call.Inputs)
                     .slice(Index + 1, P.Components.size())));
          Index += P.Components.size();
        } else {
          std::vector<ExprPtr> Leaves;
          const auto Members = Signature.MIPSRecords
                                   ? sourceValueMembers(P.Type)
                                   : sourceABIValueMembers(P.Type);
          for (const auto &Member : Members)
            Leaves.push_back(
                sourceScalarValue(Call.Inputs[++Index], Member.Type));
          if (P.Type->Kind == NdTypeKind::Int) {
            auto Value = HighExpr::makeBinop(NdOp::CONCAT, Leaves.back(),
                                             Leaves.front());
            Value->Type = NdType::makeInt(P.Type->Size, false);
            Hinted.push_back(std::move(Value));
          } else {
            Hinted.push_back(HighExpr::makeRecord(P.Type, std::move(Leaves)));
          }
        }
      }
    }
    if (ResultStorage)
      Hinted.push_back(medvarToExpr(Call.Inputs[Call.NumInputs - 1]));
    // A validated call-site declaration fixes every operand and its width.
    // A register scan can see the whole register or unrelated setup past
    // that declared list; neither may replace these bound operands.
    // A zero-argument binding is also complete, without a heuristic scan.
    if (Hinted.empty() || Signature.HasExplicitABI ||
        Call.SourceCallHint->CallKind == SourceCallTypeHint::Kind::Analyst)
      return Hinted;
  }

  const int MaxArgs = limits::kMaxCallArgs;
  std::vector<ExprPtr> Found(MaxArgs);
  // The value an observed setup write leaves in each argument register.
  std::vector<std::optional<MedVar>> FoundSource(MaxArgs);

  const auto &TRI = getTargetRegInfo(TargetArch);
  const BinaryFormat Format =
      Image ? Image->abiFormat() : BinaryFormat::Unknown;
  const auto ParamRegs = TRI.integerParamRegs(Format);
  const CallArgumentConvention *Convention =
      callArgumentConvention(TargetArch, Format);
  const call_args_detail::CallArgPolicy *Policy =
      call_args_detail::callArgPolicy(TargetArch, Format);
  const auto IntLayout = TRI.integerArgumentLayout(Format);
  auto integerSlot = [&](uint64_t RegOff) -> int {
    // With positional slots `regToArgIdx` maps XMM0 onto slot 0, same as
    // RCX. A `movups` leftover is not integer `this` for cstr/GetLength.
    if (Convention && Convention->PositionalArgumentSlots)
      return IntLayout.registerIndex(RegOff);
    return regToArgIdx(RegOff);
  };
  const uint64_t SpRegOff = TRI.StackPointer;

  bool ReachedBlockStart = true;
  for (int J = static_cast<int>(CallIdx) - 1; J >= 0; --J) {
    const MedOp &Prev = Ops[J];
    if (endsCallArgumentSetup(Prev, /*RegistersOnly=*/true)) {
      ReachedBlockStart = false;
      break;
    }
    if (call_args_detail::isNoopRegisterCopy(Prev) ||
        call_args_detail::isLandingPadEntryState(Prev, CurBlock))
      continue;
    if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size > 0) {
      const int ArgIdx = integerSlot(Prev.Output.RegOff);
      if (ArgIdx >= 0 && ArgIdx < MaxArgs && !Found[ArgIdx]) {
        // The low register the lifter syncs after a whole register's write
        // is no narrower argument: after `lea rdi, [rip + s]` the call reads
        // all of RDI, as MedABIPass does.
        const bool Copy = Prev.Opcode == NdOp::COPY && Prev.NumInputs >= 1;
        const MedVar Whole =
            Copy || Prev.Opcode == NdOp::SUBBYTES
                ? argRegSourceValueInBlock(CurBlock, J, TRI, IntLayout)
                : Prev.Output;
        if (Copy || Whole.Size > Prev.Output.Size) {
          Found[ArgIdx] = medvarToExpr(Whole);
          FoundSource[ArgIdx] = Whole;
        } else {
          Found[ArgIdx] = medOpToExpr(Prev);
          FoundSource[ArgIdx] = Prev.Output;
        }
      }
    }
  }
  // A write in this block follows its entry PHIs and reaches the call.
  // Recover an entry PHI only for slots without an in-block write below.

  std::vector<call_args_detail::CallArgScan::OpWindow> ExtraWindows;
  auto blockById = [&](int Id) -> const MedBlock * {
    if (!CurMed)
      return nullptr;
    for (const auto &Blk : CurMed->Blocks)
      if (Blk.Id == Id)
        return &Blk;
    return nullptr;
  };
  // `COPY R9 = RDI.61` after `COPY RDI.59 = rax` leaves a dangling SSA.
  // Walk the trailing window for the last write of that register.
  auto exprFromWindowValue = [&](MedVar V, const std::vector<MedOp> &Ops,
                                 int Before) -> ExprPtr {
    const BinaryFormat Format =
        Image ? Image->abiFormat() : BinaryFormat::Unknown;
    const bool GoCode = Image && CurMed && isGoCode(*Image, CurMed->Entry);
    auto preserved = [&](const MedVar &Reg) {
      return Reg.Kind == MedVar::Reg &&
             call_args_detail::isCallPreservedReg(TRI, Format, GoCode,
                                                  Reg.RegOff, Reg.Size);
    };
    for (int Peel = 0;
         Peel <
         ::neverd::limits::ir::kCallArgCollectionExprFromWindowValuePeelLimit;
         ++Peel) {
      ExprPtr E = medvarToExpr(V);
      if (E && E->Kind != ExprKind::Undef)
        return E;
      if (V.Kind != MedVar::Reg && V.Kind != MedVar::Temp)
        return E;
      bool Progress = false;
      for (int K = Before; K >= 0; --K) {
        const MedOp &Def = Ops[static_cast<size_t>(K)];
        const bool SameSsa = Def.Output.Id == V.Id &&
                             Def.Output.SSAVer == V.SSAVer &&
                             Def.Output.Size > 0;
        const bool SameReg =
            V.Kind == MedVar::Reg && Def.Output.Kind == MedVar::Reg &&
            Def.Output.Size > 0 && Def.Output.RegOff == V.RegOff;
        if (SameSsa || SameReg) {
          if (Def.Opcode == NdOp::CALL || Def.Opcode == NdOp::INDIR_CALL ||
              Def.Opcode == NdOp::INTRINSIC)
            return medOpToExpr(Def);
          if (Def.Opcode == NdOp::COPY && Def.NumInputs >= 1) {
            ExprPtr Src = medvarToExpr(Def.Inputs[0]);
            if (Src && Src->Kind != ExprKind::Undef)
              return Src;
            V = Def.Inputs[0];
            Before = K - 1;
            Progress = true;
            break;
          }
          if ((Def.Opcode == NdOp::SUBBYTES || Def.Opcode == NdOp::INT_ZEXT ||
               Def.Opcode == NdOp::INT_SEXT || Def.Opcode == NdOp::CAST) &&
              Def.NumInputs >= 1) {
            V = Def.Inputs[0];
            Before = K - 1;
            Progress = true;
            break;
          }
          ExprPtr D = medOpToExpr(Def);
          if (D && D->Kind != ExprKind::Undef)
            return D;
        }
        if (call_args_detail::endsCallSetup(Def) && !preserved(V))
          break;
      }
      if (!Progress)
        return E;
    }
    return medvarToExpr(V);
  };
  auto predSetupExpr = [&](const MedVar &LiveIn) -> ExprPtr {
    const MedBlock *Pred = nullptr;
    const MedOp *Def = nullptr;
    int DefIdx = -1;
    int Hits = 0;
    if (CurMed) {
      for (const auto &Blk : CurMed->Blocks) {
        for (int I = 0; I < static_cast<int>(Blk.Ops.size()); ++I) {
          const MedOp &Op = Blk.Ops[static_cast<size_t>(I)];
          if (Op.Output.Id != LiveIn.Id || Op.Output.SSAVer != LiveIn.SSAVer)
            continue;
          ++Hits;
          Pred = &Blk;
          Def = &Op;
          DefIdx = I;
        }
      }
    }
    if (Hits != 1) {
      Pred = nullptr;
      Def = nullptr;
      DefIdx = -1;
      for (int PredId : CurBlock.Preds) {
        Pred = blockById(PredId);
        if (!Pred)
          continue;
        for (int I = 0; I < static_cast<int>(Pred->Ops.size()); ++I) {
          const MedOp &Op = Pred->Ops[static_cast<size_t>(I)];
          if (Op.Output.Id == LiveIn.Id && Op.Output.SSAVer == LiveIn.SSAVer) {
            Def = &Op;
            DefIdx = I;
            break;
          }
        }
        if (Def)
          break;
      }
    }
    if (!Def)
      return medvarToExpr(LiveIn);
    ExprPtr E = medOpToExpr(*Def);
    if (E && E->Kind != ExprKind::Undef)
      return E;
    if (Def->Opcode == NdOp::COPY && Def->NumInputs >= 1 && Pred)
      E = exprFromWindowValue(Def->Inputs[0], Pred->Ops, DefIdx - 1);
    if (E && E->Kind != ExprKind::Undef)
      return E;
    if (Pred)
      return exprFromWindowValue(LiveIn, Pred->Ops, DefIdx - 1);
    return E;
  };
  // A join that brings the register's incoming value on some path carries
  // nothing the function passes.
  auto EntryJoin = [&](const MedVar &LiveIn) {
    JoinsSeen.clear();
    return PhiOutputVars.count(varKey(LiveIn)) && !SetInFunction(LiveIn);
  };
  auto tryPredSetupArg = [&](int K) -> bool {
    MedVar LiveIn;
    if (!ReachingAtCall(ParamRegs[K], LiveIn))
      return false;
    if (!isCallArgSetupDef(CurBlock, LiveIn, ParamRegs[K]) || EntryJoin(LiveIn))
      return false;
    ExprPtr E = predSetupExpr(LiveIn);
    if (!E || E->Kind == ExprKind::Undef)
      return false;
    // Keep the SSA origin just as for a local setup. A predecessor PHI
    // can merge only kills from earlier calls, including on a backedge;
    // its expression alone cannot distinguish that from a real argument.
    FoundSource[K] = LiveIn;
    Found[K] = std::move(E);
    return true;
  };
  // Join `mov edx; jmp call` keeps a dominating `lea r8` in the shared
  // fork. Leftover r9 from an earlier Find is not that fork write.
  auto tryDominatingForkSetup = [&](int K) -> bool {
    if (Found[K] || CurBlock.Preds.size() < 2)
      return false;
    std::optional<int> ForkId;
    for (int PredId : CurBlock.Preds) {
      const MedBlock *Pred = blockById(PredId);
      if (!Pred || Pred->Preds.size() != 1)
        return false;
      if (!ForkId)
        ForkId = Pred->Preds[0];
      else if (*ForkId != Pred->Preds[0])
        return false;
    }
    const MedBlock *Fork = ForkId ? blockById(*ForkId) : nullptr;
    if (!Fork)
      return false;
    MedVar LiveIn;
    if (!ReachingAtCall(ParamRegs[K], LiveIn))
      return false;
    for (const auto &Op : Fork->Ops) {
      if (Op.Output.Id != LiveIn.Id || Op.Output.SSAVer != LiveIn.SSAVer)
        continue;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
          Op.Inputs[0].Kind == MedVar::Reg &&
          Op.Inputs[0].RegOff == ParamRegs[K] &&
          Op.Inputs[0].Id == Op.Output.Id &&
          Op.Inputs[0].SSAVer == Op.Output.SSAVer)
        return false;
      if (Op.Output.Kind != MedVar::Reg || Op.Output.RegOff != ParamRegs[K] ||
          Op.Output.Size == 0)
        return false;
      Found[K] = medOpToExpr(Op);
      return true;
    }
    return false;
  };
  auto takePrecedingSetup = [&](int K) {
    return tryPredSetupArg(K) || tryDominatingForkSetup(K);
  };
  auto reachingAtEntry = [&](uint64_t RegOff, MedVar &LiveIn) {
    return ReachingAtCall(RegOff, LiveIn);
  };
  auto toExpr = [this](const MedVar &V) { return medvarToExpr(V); };
  auto opToExpr = [this](const MedOp &Op) { return medOpToExpr(Op); };
  auto argIdx = [this](uint64_t RegOff) { return regToArgIdx(RegOff); };
  auto paramIdx = [this](const MedVar &V) { return abiParamIndex(V); };
  auto uniqueDef = [this](const MedVar &V) { return uniqueMedDefinition(V); };
  auto uniquePhi = [this](const MedVar &V) { return uniqueMedPhi(V); };
  call_args_detail::CallArgContext Ctx{Found,
                                       MaxArgs,
                                       ParamRegs,
                                       CurBlock,
                                       CurMed,
                                       toExpr,
                                       opToExpr,
                                       integerSlot,
                                       argIdx,
                                       paramIdx,
                                       reachingAtEntry,
                                       exprFromWindowValue,
                                       takePrecedingSetup,
                                       uniqueDef,
                                       uniquePhi};

  // A block boundary (an EH state change, a split `cmp/jnz`) can isolate the
  // CALL from setup at the end of its single predecessor; the convention
  // says whether to read it there. An Itanium call-site row GCC starts at
  // the call itself draws such a boundary under every convention: the setup
  // before it falls through to the call.
  const bool AtBoundary =
      ReachedBlockStart && CallIdx == 0 && CurBlock.Preds.size() == 1;
  const bool RowStartsAtCall =
      AtBoundary && CurMed && CurMed->ExceptionMetadata &&
      CurMed->ExceptionMetadata->Itanium &&
      detail::startsCallSite(*registerWalks(), CurBlock.StartAddr);
  if (AtBoundary &&
      ((Policy && Policy->ReadsPredecessorWindow) || RowStartsAtCall)) {
    for (int PredId : CurBlock.Preds) {
      const MedBlock *Pred = blockById(PredId);
      if (!Pred || Pred->Ops.empty())
        continue;
      if (!(Policy && Policy->ReadsPredecessorWindow) &&
          (Pred->Succs.size() != 1 || Pred->EndAddr != CurBlock.StartAddr))
        continue;
      ExtraWindows.push_back(
          {&Pred->Ops, static_cast<int>(Pred->Ops.size()) - 1});
      if (Policy && Policy->TakePredecessorRegisters)
        Policy->TakePredecessorRegisters(Ctx, *Pred, FoundSource);
      else if (RowStartsAtCall)
        call_args_detail::takePredecessorRegisters(Ctx, *Pred, FoundSource);
    }
  }

  // A variadic callee that saves the vector argument registers takes every
  // integer and vector argument register, as its parameters say: a caller
  // passes the ones it sets, and the vector registers' low doubles carry its
  // floating arguments.  Its summary lists none of them.
  const VariadicVectorCallee *VariadicCallee = nullptr;
  if (VariadicVectorCallees && CallIdx < Ops.size() &&
      Ops[CallIdx].Opcode == NdOp::CALL && Ops[CallIdx].NumInputs >= 1 &&
      Ops[CallIdx].Inputs[0].isConst())
    if (const auto Callee =
            VariadicVectorCallees->find(Ops[CallIdx].Inputs[0].ConstVal);
        Callee != VariadicVectorCallees->end())
      VariadicCallee = &Callee->second;

  if (ReachedBlockStart) {
    int MaxRegArg = -1;
    for (int K = 0; K < MaxArgs; ++K)
      if (Found[K] && Found[K]->Kind != ExprKind::Undef)
        MaxRegArg = K;
    // Fill holes below the highest written slot.  Do not extend arity with
    // live-in r9 when the call only wrote rcx/rdx/r8 (GSHandlerCheckCommon).
    int FillLast = MaxRegArg;
    if (Policy && Policy->RecoverCallOnlySetup && MaxRegArg < 0)
      Policy->RecoverCallOnlySetup(Ctx, FillLast);
    // An indirect call whose own block sets no argument register takes the
    // consecutive setup writes of the block before it (`mov rdi, [rdi]; test
    // rdi, rdi; je; mov rax, [rdi]; call [rax+58h]`) when its calling
    // convention says so, never padded to this function's own parameters.  A
    // direct callee has its own summary.
    if (Convention && Convention->IndirectCallsTakePrecedingSetup &&
        MaxRegArg < 0 && CallIdx < Ops.size() &&
        Ops[CallIdx].Opcode == NdOp::INDIR_CALL &&
        Ops[CallIdx].CalleeRegisterArgs < 0 && !Ops[CallIdx].SourceCallHint) {
      for (int K = 0; K < static_cast<int>(ParamRegs.size()) && K < MaxArgs;
           ++K) {
        if ((!tryPredSetupArg(K) && !tryDominatingForkSetup(K)) || !Found[K] ||
            Found[K]->Kind == ExprKind::Undef) {
          Found[K] = nullptr;
          break;
        }
        FillLast = K;
      }
    }
    if (Policy && Policy->ExtendWrittenArgs && MaxRegArg >= 0)
      Policy->ExtendWrittenArgs(Ctx, MaxRegArg, FillLast);
    // A C library import reads its fixed parameters however the call is
    // reached: one set before this block, on each path into it, is the
    // value reaching the call (`fprintf(stderr, fmt)` after a join; a
    // `jmp rax` alone in its block in register_tm_clones).  Where an import
    // takes every argument on the stack (i386), none is in a register.
    const unsigned Fixed =
        Convention && Convention->RegparmOnlyForInternalCalls
            ? 0
            : importFixedArgCount(CallIdx, Ops, ResolvedSlot);
    if (Fixed)
      FillLast =
          std::max(FillLast, std::min(static_cast<int>(Fixed),
                                      static_cast<int>(ParamRegs.size())) -
                                 1);
    // A jump can hand on the incoming registers. A returning PLT call
    // isolated by an exception table needs independent setup evidence:
    // a parameter untouched at this site alone says nothing about arity.
    const bool ProtectedInput =
        RowStartsAtCall && MaxRegArg < 0 && !CurBlock.ExceptionalSuccs.empty();
    int Forwarded = 0;
    if (!Fixed && !(Policy && Policy->FillUnwrittenParams) &&
        CallIdx < Ops.size() && (Ops[CallIdx].IsTailCall || ProtectedInput))
      Forwarded = forwardedParameterCount(CallIdx, Ops, ParamRegs);
    FillLast = std::max(FillLast, std::min(Forwarded, MaxArgs) - 1);
    // Whether \p Value is what the register at \p RegOff held when this
    // function was entered: its parameter, or the copy of it the entry makes.
    auto HoldsIncoming = [&](const MedVar &Value, uint64_t RegOff) {
      if (Value.Kind == MedVar::Param)
        return Value.RegOff == RegOff;
      if (Value.Kind != MedVar::Reg || Value.RegOff != RegOff ||
          PhiOutputVars.count(varKey(Value)))
        return false;
      const MedOp *Def = uniqueMedDefinition(Value);
      return Def ? Def->Opcode == NdOp::COPY && Def->NumInputs >= 1 &&
                       Def->Inputs[0] == Def->Output
                 : Value.SSAVer == 0;
    };
    for (int K = 0; K <= FillLast && K < static_cast<int>(ParamRegs.size());
         ++K) {
      if (Found[K])
        continue;
      // An import's fixed argument may be a parameter this function only
      // passes on, which its entry holds no copy of (`open(path, 0)` with
      // RDI untouched).
      const bool PassedOn = K > MaxRegArg && K < Forwarded;
      MedVar LiveIn;
      if (!ReachingAtCall(ParamRegs[K], LiveIn,
                          /*ParameterAtEntry=*/K < static_cast<int>(Fixed) ||
                              K < Forwarded)) {
        // Past what the block sets, the first register without one value on
        // every path ends what is passed on.
        if (PassedOn)
          break;
        continue;
      }
      // A join with an unknown incoming value normally ends the arguments.
      // A named System V register still occupies its slot when the callee
      // specializes away its use. Keep the join, including its unknown
      // paths, so it cannot discard later arguments set in this iteration.
      // A previous call's clobber and a lost incoming parameter still end
      // the scan.
      const bool Named =
          VariadicCallee && K < VariadicCallee->NamedIntegerRegisters;
      if ((!Named && EntryJoin(LiveIn)) ||
          (K >= static_cast<int>(Fixed) && LeftByCall(LiveIn, ParamRegs[K])) ||
          (PassedOn && !HoldsIncoming(LiveIn, ParamRegs[K]))) {
        std::fill(Found.begin() + K, Found.end(), nullptr);
        break;
      }
      Found[K] = medvarToExpr(LiveIn);
    }
  }

  if (Policy && Policy->ResolvePassThroughParams && CurMed)
    Policy->ResolvePassThroughParams(Ctx);

  // A floating argument is the low bytes of its vector register the callee
  // reads; the register's other lanes, perhaps never defined, are no part
  // of it.
  auto CallInput = [&](const MedOp &Call, unsigned Input) {
    ExprPtr Value = medvarToExpr(Call.Inputs[Input]);
    const uint16_t Width = Call.vectorArgumentWidth(Input);
    if (Width && Value->Type && Width < Value->Type->Size) {
      Value =
          HighExpr::makeBinop(NdOp::SUBBYTES, Value, HighExpr::makeConst(0, 4));
      Value->Type = NdType::makeInt(Width, false);
    }
    if (recoveredVariadicVectorArgument(Call, Input, TargetArch, Format)) {
      auto Carrier = NdType::makeInt(16, false);
      Carrier->SourceName = kSourceAArch64Vector128CType;
      Value = HighExpr::makeBitCast(std::move(Value), std::move(Carrier));
    }
    return Value;
  };
  // A summarized callee published exactly the register arguments it reads
  // as the CALL's inputs (LowToMed); SSA already renamed them to the values
  // reaching the call, including a caller's pass-through argument.
  if (CallIdx < Ops.size() && Ops[CallIdx].CalleeRegisterArgs >= 0 &&
      !Ops[CallIdx].SourceCallHint) {
    const MedOp &Call = Ops[CallIdx];
    // The C++ declaration still takes this when the callee's machine
    // summary proves it unread. Preserve the caller's reaching object
    // address for ordinary calls and exception thunks alike.
    if (TargetArch == Arch::X64 && Format == BinaryFormat::COFF &&
        Call.Opcode == NdOp::CALL && Call.NumInputs == 1 &&
        Call.Inputs[0].isConst() && Call.CalleeRegisterArgs == 0 &&
        Call.RegisterContract == CallRegisterContract::Platform &&
        isMsvcDestructorName(calleeDisplayName(Call.Inputs[0].ConstVal))) {
      MedVar Receiver;
      const uint64_t Register = ParamRegs.front();
      if (ReachingAtCall(Register, Receiver, /*ParameterAtEntry=*/true) &&
          Receiver.Size == TRI.PointerSize && SetInFunction(Receiver) &&
          !LeftByCall(Receiver, Register)) {
        if (FoundSource.front())
          return {exprFromWindowValue(Receiver, Ops,
                                      static_cast<int>(CallIdx) - 1)};
        return {predSetupExpr(Receiver)};
      }
      return {HighExpr::makeConst(0, TRI.PointerSize)};
    }
    const int RegisterSlots = static_cast<int>(ParamRegs.size());
    for (int I = 0; I < RegisterSlots && I < MaxArgs; ++I)
      Found[I] = I < Call.CalleeRegisterArgs && 1 + I < Call.NumInputs
                     ? CallInput(Call, static_cast<unsigned>(1 + I))
                     : nullptr;
    // So did its floating arguments, which follow the register arguments
    // below: a vector register the scan above saw written is none, nor the
    // stack argument its slot index would otherwise read as.
    if (Call.CalleeVectorArgs >= 0)
      for (uint64_t Vector : TRI.FPParamRegs)
        if (const int K = integerSlot(Vector);
            K >= RegisterSlots && K < MaxArgs)
          Found[K] = nullptr;
  }

  // `mov r8d, [p+field]; call` is often `LOAD t; ZEXT r8, t`. The zext is the
  // last param-reg write, so the call would keep a dangling SSA of t if the
  // load assign is later DCE'd. The argument is the loaded value.
  auto sameSsaDef = [](const MedVar &Out, const MedVar &Wanted) {
    if (Out.Id != Wanted.Id || Out.SSAVer != Wanted.SSAVer || Out.Size == 0 ||
        Out.Kind != Wanted.Kind)
      return false;
    if (Out.Kind == MedVar::Reg)
      return Out.RegOff == Wanted.RegOff;
    return true;
  };
  auto attachProducingLoad = [&](ExprPtr E, const std::vector<MedOp> &Win,
                                 int Before) -> ExprPtr {
    if (!E)
      return E;
    const HighExpr *Cur = E.get();
    bool PeeledView = false;
    for (int Peel = 0;
         Peel < ::neverd::limits::ir::
                    kCallArgCollectionAttachProducingLoadPeelLimit &&
         Cur;
         ++Peel) {
      if (Cur->Kind == ExprKind::Load)
        return E;
      const bool View =
          (Cur->Kind == ExprKind::UnaryOp &&
           (Cur->Op == NdOp::INT_ZEXT || Cur->Op == NdOp::INT_SEXT ||
            Cur->Op == NdOp::CAST)) ||
          Cur->Kind == ExprKind::Cast || Cur->Kind == ExprKind::BitCast;
      if (!View || Cur->Operands.empty() || !Cur->Operands[0])
        break;
      PeeledView = true;
      Cur = Cur->Operands[0].get();
    }
    // A bare live-in register is not a widened load. Matching Id/SSA across
    // Kind would steal a later integer LOAD onto a dominating `lea rcx`.
    if (!PeeledView || !Cur || Cur->Kind != ExprKind::Var || Cur->Var.Id < 0)
      return E;
    MedVar Wanted = Cur->Var;
    for (int K = Before; K >= 0; --K) {
      const MedOp &Def = Win[static_cast<size_t>(K)];
      if (!sameSsaDef(Def.Output, Wanted))
        continue;
      if (Def.Opcode == NdOp::LOAD)
        return medOpToExpr(Def);
      if ((Def.Opcode == NdOp::COPY || Def.Opcode == NdOp::INT_ZEXT ||
           Def.Opcode == NdOp::INT_SEXT || Def.Opcode == NdOp::CAST) &&
          Def.NumInputs >= 1) {
        Wanted = Def.Inputs[0];
        continue;
      }
      break;
    }
    return E;
  };
  auto uniqueLoadDef = [&](const MedVar &V) -> const MedOp * {
    if (!CurMed || V.Id < 0)
      return nullptr;
    const MedOp *Definition = uniqueMedDefinition(V);
    return Definition && Definition->Opcode == NdOp::LOAD ? Definition
                                                          : nullptr;
  };
  std::function<ExprPtr(ExprPtr, int)> inlineUniqueLoadVars =
      [&](ExprPtr E, int Depth) -> ExprPtr {
    if (!E ||
        Depth >
            ::neverd::limits::ir::
                kCallArgCollectionMedToHighConverterCollectCallArgsInlineUniqueLoadVarsDepthLimit)
      return E;
    if (E->Kind == ExprKind::Var) {
      if (const MedOp *Load = uniqueLoadDef(E->Var))
        return inlineUniqueLoadVars(medOpToExpr(*Load), Depth + 1);
      return E;
    }
    if (E->Kind != ExprKind::BinOp && E->Kind != ExprKind::UnaryOp &&
        E->Kind != ExprKind::Load && E->Kind != ExprKind::Cast &&
        E->Kind != ExprKind::BitCast)
      return E;
    auto Copy = std::make_shared<HighExpr>(*E);
    for (auto &Op : Copy->Operands)
      Op = inlineUniqueLoadVars(Op, Depth + 1);
    return Copy;
  };
  auto attachProducingLoadFromWindows = [&](ExprPtr E) -> ExprPtr {
    ExprPtr Attached =
        attachProducingLoad(E, Ops, static_cast<int>(CallIdx) - 1);
    if (Attached && Attached->Kind == ExprKind::Load)
      return Attached;
    for (const auto &Window : ExtraWindows) {
      if (!Window.Ops)
        continue;
      Attached = attachProducingLoad(E, *Window.Ops, Window.Before);
      if (Attached && Attached->Kind == ExprKind::Load)
        return Attached;
    }
    if (!CurMed || !E)
      return E;
    const HighExpr *Cur = E.get();
    bool PeeledView = false;
    for (int Peel = 0;
         Peel < ::neverd::limits::ir::
                    kCallArgCollectionAttachProducingLoadFromWindowsPeelLimit &&
         Cur;
         ++Peel) {
      if (Cur->Kind == ExprKind::Load)
        return E;
      const bool View =
          (Cur->Kind == ExprKind::UnaryOp &&
           (Cur->Op == NdOp::INT_ZEXT || Cur->Op == NdOp::INT_SEXT ||
            Cur->Op == NdOp::CAST)) ||
          Cur->Kind == ExprKind::Cast || Cur->Kind == ExprKind::BitCast;
      if (!View || Cur->Operands.empty() || !Cur->Operands[0])
        break;
      PeeledView = true;
      Cur = Cur->Operands[0].get();
    }
    if (!PeeledView || !Cur || Cur->Kind != ExprKind::Var)
      return E;
    if (const MedOp *UniqueLoad = uniqueLoadDef(Cur->Var))
      return medOpToExpr(*UniqueLoad);
    return E;
  };
  for (int K = 0; K < MaxArgs; ++K) {
    if (!Found[K])
      continue;
    Found[K] = attachProducingLoadFromWindows(Found[K]);
    if (Found[K] && Found[K]->Kind == ExprKind::Load)
      Found[K] = inlineUniqueLoadVars(Found[K], 0);
  }

  // A call through a pointer passes no register argument where only directly
  // called internal functions take them and an unknown callee takes every
  // argument on the stack (an ELF or Mach-O i386 image; a Windows one may
  // call __thiscall or __fastcall code), as MedIR's recovery has it
  // (MedABIPass).  Its stack arguments then start at the first position.
  if (Convention && Convention->RegparmOnlyForInternalCalls && Image &&
      CallIdx < Ops.size() && Ops[CallIdx].Opcode == NdOp::INDIR_CALL &&
      !Ops[CallIdx].SourceCallHint &&
      !(Convention->ImportsMayTakeRegisterArguments &&
        Convention->ImportsMayTakeRegisterArguments(*Image)))
    for (size_t K = 0; K < ParamRegs.size() && K < static_cast<size_t>(MaxArgs);
         ++K)
      Found[K] = nullptr;

  // Stack arguments follow the register arguments found, though a variadic
  // callee's follow every register: a store to the outgoing area before a
  // call that sets fewer is the caller's own (clang's `movsd [rsp], xmm1`
  // keeping a double across the call), not an argument in a register's place.
  int FirstStackSlot = 0;
  if (VariadicCallee)
    FirstStackSlot = static_cast<int>(ParamRegs.size());
  else
    for (int K = 0; K < MaxArgs; ++K) {
      if (Found[K] && Found[K]->Kind != ExprKind::Undef)
        FirstStackSlot = K + 1;
      else
        break;
    }

  call_args_detail::CallArgScan Scan;
  Scan.Function = CurMed;
  Scan.Ops = &Ops;
  Scan.CallIdx = CallIdx;
  Scan.SpRegOff = SpRegOff;
  Scan.TRI = &TRI;
  Scan.Image = Image;
  Scan.TheArch = TargetArch;
  Scan.Convention = Convention;
  Scan.MaxArgs = MaxArgs;
  std::string BoundedImport;
  if (CallIdx < Ops.size() && !Ops[CallIdx].SourceCallHint) {
    const MedOp &Call = Ops[CallIdx];
    Scan.CalleeRegisterArgs = Call.CalleeRegisterArgs;
    Scan.CalleeStackArgs = Call.CalleeStackArgs;
    Scan.HeaderVariadic = Call.CalleeVariadicFrom >= 0;
    // A bounded libc vararg contract also keeps the stack tail open. Its
    // register-bank summary is not a complete fixed prototype; the shared
    // consumption bound applies only after collecting the stack slots.
    const va_t ImportKey = Call.NumInputs && Call.Inputs[0].isConst()
                               ? Call.Inputs[0].ConstVal
                               : ResolvedSlot;
    if (Image && !Image->functionHasBytePatch(ImportKey) &&
        (!PrototypeArgumentCallees ||
         !PrototypeArgumentCallees->count(ImportKey))) {
      const auto Import = importCalleeName(*Image, ImportKey);
      if (!Import.empty() && boundedLibcArgumentCount(Image, Import)) {
        Scan.HeaderVariadic = true;
        BoundedImport = Import;
      }
    }
    Scan.CalleeInImage =
        Call.Opcode == NdOp::CALL && Call.NumInputs >= 1 &&
        Call.Inputs[0].isConst() &&
        (!Image || importCalleeName(*Image, Call.Inputs[0].ConstVal).empty());
  }
  Scan.FirstStackSlot = FirstStackSlot;
  // A tail jump that returns a register pair or struct still leaves on the
  // entry stack: the forwarder remodel unpacks its result into the field
  // registers between the call and the RETURN, at the call's address.
  size_t AfterCall = CallIdx + 1;
  while (AfterCall < Ops.size() && Ops[AfterCall].Opcode == NdOp::SUBBYTES &&
         Ops[AfterCall].Addr == Ops[CallIdx].Addr &&
         Ops[AfterCall].NumInputs >= 1 &&
         Ops[AfterCall].Inputs[0] == Ops[CallIdx].Output)
    ++AfterCall;
  Scan.TailJump = AfterCall < Ops.size() &&
                  Ops[AfterCall].Opcode == NdOp::RETURN &&
                  Ops[AfterCall].Addr == Ops[CallIdx].Addr;
  Scan.Indirect =
      CallIdx < Ops.size() && Ops[CallIdx].Opcode == NdOp::INDIR_CALL;
  Scan.StoreScanWindow = limits::kCallArgStoreScanWindow;
  Scan.ExtraWindows = ExtraWindows;
  auto ToExpr = [this](const MedVar &V) { return medvarToExpr(V); };
  Scan.ToExpr = ToExpr;
  auto ReachingRegArg = [&](int Index) -> ExprPtr {
    if (Index < 0 || Index >= static_cast<int>(ParamRegs.size()))
      return nullptr;
    // What earlier calls left there passes no value where the callee is not
    // known to read the register: the slot still takes its place, as zero.
    // A register it reads keeps its unknown value.
    MedVar LiveIn;
    if (ReachingAtCall(ParamRegs[Index], LiveIn)) {
      const bool Read =
          CallIdx < Ops.size() && Ops[CallIdx].CalleeRegisterArgs > Index;
      return !Read && LeftByCall(LiveIn, ParamRegs[Index])
                 ? nullptr
                 : medvarToExpr(LiveIn);
    }
    // A register this function never writes, at its only call, still holds
    // its incoming value: a recovered parameter is passed straight through.
    if (auto Param = untouchedParamRegister(ParamRegs[Index]))
      return medvarToExpr(*Param);
    return nullptr;
  };
  Scan.ReachingRegArg = ReachingRegArg;
  auto IsOwnParameter = [&](int Index) {
    return CurMed && Index >= 0 && Index < static_cast<int>(ParamRegs.size()) &&
           llvm::any_of(
               CurMed->Params,
               [&](const MedVar &P) { return P.RegOff == ParamRegs[Index]; });
  };
  Scan.IsOwnParameter = IsOwnParameter;
  auto OwnStackParam = [&](int Index) -> ExprPtr {
    if (CurMed)
      for (const MedVar &P : CurMed->Params)
        if (P.Kind == MedVar::Param && P.Id == Index && P.RegOff == kNoParamReg)
          return medvarToExpr(P);
    return nullptr;
  };
  Scan.OwnStackParam = OwnStackParam;
  // The single definition of \p V in this function, or null.
  auto UniqueDef = [&](const MedVar &V) { return uniqueMedDefinition(V); };
  auto EntryOffsetOf = [&](const MedVar &V) -> std::optional<int64_t> {
    if (!CurMed)
      return std::nullopt;
    indexMedDefinitions();
    return EntryStackOffsets->offset(V);
  };
  Scan.EntryOffsetOf = EntryOffsetOf;
  // An outgoing stack argument is placed by the stack pointer the call is
  // made with (CallArgCollectionX86.cpp): the last one its block defines, or
  // else the one reaching the block.
  MedVar CallStack;
  bool CallStackKnown = false;
  for (size_t J = CallIdx; J-- > 0;)
    if (const MedOp &Op = Ops[J]; Op.Output.Kind == MedVar::Reg &&
                                  Op.Output.RegOff == SpRegOff &&
                                  Op.Output.Size) {
      CallStack = Op.Output;
      CallStackKnown = true;
      break;
    }
  if (!CallStackKnown)
    CallStackKnown = reachingRegAtBlockEntry(CurBlock, SpRegOff, CallStack);
  if (CallStackKnown)
    Scan.CallStackEntryOffset = EntryOffsetOf(CallStack);
  // A frame realigned by `and esp, -16` relates the two only through its
  // alignment, as call-ABI recovery's call-SP map does (MedABIPass.cpp).
  auto CallStackOffsetOf =
      [&](const MedVar &Address) -> std::optional<int64_t> {
    if (!CurMed || !CallStackKnown)
      return std::nullopt;
    indexMedDefinitions();
    return EntryStackOffsets->callOffsetFrom(Address, CallStack);
  };
  Scan.CallStackOffsetOf = CallStackOffsetOf;
  // Arguments that differ by the way to the call are stored before the ways
  // meet, ahead of the blocks the scan reads.
  auto StoredOnSomeWay = [&](int64_t Offset) {
    std::set<int> Seen;
    std::vector<std::pair<const MedBlock *, size_t>> Pending{
        {&CurBlock, CallIdx}};
    while (!Pending.empty()) {
      const auto [Block, Before] = Pending.back();
      Pending.pop_back();
      size_t J = std::min(Before, Block->Ops.size());
      while (J > 0 && !call_args_detail::endsCallSetup(Block->Ops[J - 1])) {
        const MedOp &Op = Block->Ops[--J];
        if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            CallStackOffsetOf(Op.Inputs[0]) == Offset)
          return true;
      }
      if (J > 0)
        continue;
      if (Seen.size() >= limits::ir::kCallArgStoreScanBlocks)
        return true;
      for (const int Pred : Block->Preds)
        if (const MedBlock *From = blockById(Pred);
            From && Seen.insert(Pred).second)
          Pending.push_back({From, From->Ops.size()});
    }
    return false;
  };
  Scan.StoredOnSomeWay = StoredOnSomeWay;
  // A stack slot below the stack pointer an address is made from, another
  // pointer (read from memory, or a register this function received), or a
  // fixed address holds no outgoing argument.  An address this cannot
  // follow may.
  auto IsNoArgumentStore = [&](const MedVar &Address) {
    MedVar Cur = Address;
    int64_t Addend = 0;
    for (int Depth = 0; Depth <= limits::kCallArgStoreAddressDepth; ++Depth) {
      if (Cur.isConst())
        return true;
      if (Cur.Kind == MedVar::Reg && Cur.RegOff == SpRegOff)
        return Addend < 0;
      const MedOp *Def = UniqueDef(Cur);
      if (!Def)
        return Cur.Kind == MedVar::Reg && Cur.SSAVer == 0;
      if (Def->Opcode == NdOp::LOAD)
        return true;
      if ((Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT) &&
          Def->NumInputs >= 1) {
        const MedVar &In = Def->Inputs[0];
        // The identity copy that names a register's entry value: a pointer
        // this function received.
        if (In.Kind == Cur.Kind && In.RegOff == Cur.RegOff && In.Id == Cur.Id &&
            In.SSAVer == Cur.SSAVer)
          return Cur.Kind == MedVar::Reg;
        Cur = In;
        continue;
      }
      if ((Def->Opcode != NdOp::INT_ADD && Def->Opcode != NdOp::INT_SUB) ||
          Def->NumInputs != 2 || !Def->Inputs[1].isConst())
        return false;
      const int64_t C = static_cast<int64_t>(Def->Inputs[1].ConstVal);
      Addend += Def->Opcode == NdOp::INT_ADD ? C : -C;
      Cur = Def->Inputs[0];
    }
    return false;
  };
  Scan.IsNoArgumentStore = IsNoArgumentStore;
  auto IsPcRootedStore = [&](const MedOp &Store) {
    return I386PcRootedStores.count({Store.Addr, Store.OriginSeq}) != 0;
  };
  Scan.IsPcRootedStore = IsPcRootedStore;
  Scan.FrameSize = CurMed ? CurMed->FrameSize : 0;
  if (CurMed && Scan.Convention && Scan.Convention->ReservedOutgoingArea) {
    if (OwnPlacesFor != CurMed) {
      OwnPlaces.emplace(*CurMed, TRI, EntryOffsetOf);
      OwnPlacesFor = CurMed;
    }
    Scan.OwnPlaces = &*OwnPlaces;
  }
  Scan.ResolveWindow = exprFromWindowValue;

  std::vector<ExprPtr> Args;
  switch (TargetArch) {
  case Arch::X86:
  case Arch::X64:
    // HighC can run without call-setup recovery. In that path a fixed
    // SysV summary still owns every argument. Do not turn a caller spill
    // into a stack parameter after the last register the callee reads.
    if (TargetArch == Arch::X64 && Format == BinaryFormat::ELF &&
        Scan.CalleeInImage && Scan.CalleeRegisterArgs >= 0 &&
        Scan.CalleeStackArgs == 0 && !Scan.HeaderVariadic && !VariadicCallee &&
        Ops[CallIdx].CalleeVariadicRegisterFrom < 0 &&
        !(Image && Image->X86LinuxSites &&
          Image->X86LinuxSites->Loggers.contains(
              Ops[CallIdx].Inputs[0].ConstVal)))
      break;
    call_args_detail::collectCallArgsX86(Scan, CurBlock, Found, Args);
    break;
  case Arch::ARM:
    call_args_detail::collectCallArgsARM(Scan, Found, Args);
    break;
  case Arch::AArch64:
    call_args_detail::collectCallArgsAArch64(Scan, Found, Args);
    break;
  default:
    call_args_detail::collectSpilledStackArgs(Scan, Found);
    break;
  }

  if (Args.empty()) {
    for (int K = 0; K < MaxArgs; ++K) {
      if (!Found[K])
        break;
      Args.push_back(Found[K]);
    }
  }

  // A callee summary already published exactly the register arguments the
  // callee reads, SSA-renamed to their reaching values; guessing a
  // pass-through parameter for an unread slot would print the function's
  // incoming RCX where the caller loaded 0xC9.
  const bool SummarizedCallee = CallIdx < Ops.size() &&
                                Ops[CallIdx].CalleeRegisterArgs >= 0 &&
                                !Ops[CallIdx].SourceCallHint;
  // A recursive call passes this function's own parameters: its register
  // arguments are this definition's register parameters.
  const bool SelfCall = CallIdx < Ops.size() && CurMed &&
                        Ops[CallIdx].NumInputs >= 1 &&
                        Ops[CallIdx].Inputs[0].isConst() &&
                        Ops[CallIdx].Inputs[0].ConstVal == CurMed->Entry;
  // The signature this function is printed with: a native source type hint
  // when it has one, else its recovered parameters.
  const size_t OwnParamCount =
      CurMed
          ? (CurMed->SourceTypeHint ? CurMed->SourceTypeHint->Parameters.size()
                                    : CurMed->Params.size())
          : 0;
  // A recursive call passes exactly the parameters of the signature it
  // calls.  A missing register argument is this function's own parameter
  // when one was recovered for that position, else a value the call site
  // does not determine.
  const bool PassesOwnSignature =
      SelfCall && Policy && Policy->RecursiveCallsPassOwnSignature;
  auto MatchOwnSignature = [&](std::vector<ExprPtr> Collected) {
    if (!PassesOwnSignature)
      return Collected;
    if (Collected.size() > OwnParamCount)
      Collected.resize(OwnParamCount);
    for (size_t I = Collected.size(); I < OwnParamCount; ++I) {
      if (I < CurMed->Params.size() &&
          CurMed->Params[I].RegOff != kNoParamReg &&
          CurMed->Params[I].Id >= 0) {
        MedVar Param = CurMed->Params[I];
        Param.Kind = MedVar::Param;
        Param.Id = static_cast<int>(I);
        Collected.push_back(HighExpr::makeVar(Param, TypeRef{}));
      } else {
        Collected.push_back(HighExpr::makeUndef(8));
      }
    }
    return Collected;
  };
  if (Policy && Policy->FillUnwrittenParams && CurMed && !SummarizedCallee)
    Policy->FillUnwrittenParams(Ctx, Hinted.size(), SelfCall, OwnParamCount);

  auto BoundKnownCalleeArity = [&](std::vector<ExprPtr> Collected,
                                   bool InternalRegparm = false) {
    if (CallIdx >= Ops.size())
      return Collected;
    if (PassesOwnSignature)
      return MatchOwnSignature(std::move(Collected));
    const MedOp &Call = Ops[CallIdx];
    // A call to an import whose prototype the user declares, through its
    // stub or its slot, passes what call-ABI recovery gave it.
    if (PrototypeArgumentCallees) {
      if (Call.NumInputs >= 1 && Call.Inputs[0].isConst() &&
          PrototypeArgumentCallees->count(Call.Inputs[0].ConstVal))
        return Collected;
      if (CurMed)
        if (const MedCallInfo *Info =
                CurMed->findCall(CurBlock.Id, static_cast<int>(CallIdx));
            Info && PrototypeArgumentCallees->count(Info->TargetAddr))
          return Collected;
    }
    if (!BoundedImport.empty()) {
      const auto First = !Collected.empty() && Collected.front() &&
                                 Collected.front()->Kind == ExprKind::Const
                             ? std::optional(Collected.front()->ConstVal)
                             : std::nullopt;
      const auto Count = boundedLibcArgumentCount(Image, BoundedImport, First);
      Collected.resize(std::min(Collected.size(), *Count));
      return Collected;
    }
    std::string Name;
    if (Call.SourceCallHint && !Call.SourceCallHint->TargetName.empty())
      Name = Call.SourceCallHint->TargetName;
    else if (Call.NumInputs >= 1 && Call.Inputs[0].isConst())
      Name = calleeDisplayName(Call.Inputs[0].ConstVal);
    if (Name.empty())
      return Collected;
    size_t N = 0;
    if (const std::optional<size_t> Count =
            Convention && Convention->PrototypeArgCount
                ? Convention->PrototypeArgCount(Name)
                : std::nullopt) {
      // A platform prototype fixes the stack arguments too: outgoing-area
      // stores for a later call are not arguments of this one.
      N = *Count;
    } else {
      const auto Arity = libc::libcArityForSymbol(
          Name, Image ? libc::libcVariantOf(*Image) : libc::LibCVariant::GNU,
          Image ? getTargetRegInfo(Image->Arch).PointerSize : 0);
      // A linked kernel routine can share a name with a libc API
      // without sharing its signature. Keep the callee's measured inputs.
      // i386 records the regparm prefix and stack tail in MedCallInfo.
      // AArch64 can likewise have a complete call without a register
      // summary. In particular, kernel getrusage takes a third argument
      // (the output buffer) even when decompiling just its caller.
      if (!Arity)
        return Collected;
      if (Scan.CalleeInImage && Image && isLinuxKernelTypeImage(*Image) &&
          (SummarizedCallee || InternalRegparm ||
           (Image->AArch64LinuxKernel &&
            Image->statedFunctionNameAt(Call.Inputs[0].ConstVal) == Name)))
        return Collected;
      N = static_cast<size_t>(std::max(0, Arity->IntArgs) +
                              std::max(0, Arity->FpArgs));
    }
    if (Collected.size() > N)
      Collected.resize(N);
    return Collected;
  };

  // Where call-ABI recovery ended an indirect call's register arguments at
  // the register that holds its target, no scan goes past that position:
  // the target's earlier writes, which dead-code elimination left, are stale
  // there (`add r0, pc; ldr r0, [r0]; blx r0`).  Nor past one where it ended
  // them at a register that holds only what earlier calls left: a register
  // set above it, as RDX for a store, passes nothing.
  size_t TargetLimit = static_cast<size_t>(MaxArgs);
  if (CurMed)
    if (const MedCallInfo *Info =
            CurMed->findCall(CurBlock.Id, static_cast<int>(CallIdx))) {
      if (Info->TargetRegisterArgIdx >= 0)
        TargetLimit = static_cast<size_t>(Info->TargetRegisterArgIdx);
      if (Info->LeftoverRegisterArgIdx >= 0)
        TargetLimit = std::min(
            TargetLimit, static_cast<size_t>(Info->LeftoverRegisterArgIdx));
    }
  if (Hinted.empty() && CurMed) {
    if (const MedCallInfo *CI =
            CurMed->findCall(CurBlock.Id, static_cast<int>(CallIdx))) {
      // Where call-setup recovery gives a call its arguments, it gives a
      // direct call all of them, none included.  Nothing bounds an indirect
      // call's by its callee, so it takes those this function sets, up to
      // the first it does not: a register's entry value where no parameter
      // arrives, or what an earlier call left there, is no argument.  A
      // value that reaches the call through a join is one (a loop's running
      // value left in x0), though the call's block writes no register.  The
      // scan below adds what the block writes past them.  Where only direct
      // calls take register arguments (regparm), the scan alone gives an
      // unknown indirect call its stack arguments. A fixed external
      // declaration already bounded the recovered list; an indirect call
      // through its slot keeps that same list.
      const bool SetupConvention =
          Convention && Convention->ArgumentsFromCallSetup;
      // A direct call's final recovered list also owns Win64 stack slots.
      // Appending this block's adjacent locals can revive parameters removed
      // by the shared callee bound, or turn a required unknown into a stale
      // value from the emitter's independent setup scan.
      // The kernel callback's proved register prefix and stack tail
      // already describe the entire call. A stack-only rescan would
      // discard that prefix, including any address-taken frame input.
      const bool CompleteSetup =
          CI->ArgumentsFromPrototype || CI->StackAddressSetup ||
          (TargetArch == Arch::X86 && !ResolvedSlot &&
           call_args_detail::callerCleansI386Pushes(
               Scan, *CI,
               llvm::ArrayRef(FoundSource).take_front(ParamRegs.size()))) ||
          (TargetArch == Arch::X86 && CI->IsIndirect &&
           CI->ArgumentsInCalleeRegisterOrder && CI->SourceCalleeType &&
           !CI->SourceCallHint) ||
          (!CI->IsIndirect &&
           (SetupConvention ||
            (Convention && Convention->StackArgumentSummary)));
      // A loader-bound import retains its fixed contract through a captured
      // runtime pointer: an independent setup scan must not append adjacent
      // frame locals to its recovered list. Like any indirect call's, a value
      // recovery left unknown within that list still comes from the scan.
      // Where only internal calls take register arguments, the scan alone
      // gives an indirect call its stack arguments, an import's included.
      const bool KnownImport =
          Image && Convention && !Convention->RegparmOnlyForInternalCalls &&
          !importCalleeName(*Image, CI->TargetAddr).empty();
      size_t Recovered = CI->Args.size();
      size_t SetupLimit = TargetLimit;
      const auto &Call = Ops[CallIdx];
      const bool HeuristicRegisterTail =
          Call.NumInputs == 1 && !CI->ArgumentsInCalleeRegisterOrder &&
          CI->FloatingRegisterArgCount <= 0 &&
          (CI->IntegerRegisterArgCount < 0 ||
           Recovered == static_cast<size_t>(CI->IntegerRegisterArgCount)) &&
          Recovered <= ParamRegs.size();
      const auto Required =
          static_cast<size_t>(std::max<int>(Call.CalleeRegisterArgs, 0));
      if (HeuristicRegisterTail && !CI->ArgumentsFromPrototype) {
        // A required unknown also has no reaching value. Its consumer is
        // known even when the rest of the signature is missing.
        while (Recovered > Required &&
               !ReadUnknownArgument::is(CI->Args[Recovered - 1]) &&
               LeftByCall(CI->Args[Recovered - 1], ParamRegs[Recovered - 1]))
          --Recovered;
        if (Recovered < CI->Args.size())
          SetupLimit = std::min(SetupLimit, Recovered);
      }
      // For a partial AAPCS64 register bank the setup scan appends apparent
      // stack words at the first unused GPR. Do not revive local initializers
      // excluded by MedABI. A real register write or a stack operand in the
      // recovered call still takes precedence.
      if (TargetArch == Arch::AArch64 && HeuristicRegisterTail &&
          CI->IsIndirect && !CompleteSetup && !KnownImport &&
          CI->StackArgumentSlotBytes && CI->StackArgumentOffsets.empty() &&
          Recovered == CI->Args.size() && Recovered + 1 < SetupLimit &&
          Found[Recovered] && !FoundSource[Recovered] &&
          Scan.CallStackEntryOffset) {
        size_t End = Recovered;
        while (End < SetupLimit && Found[End] && !FoundSource[End])
          ++End;
        if (aapcs64OutputWords(Image, Call, CI->Args, ParamRegs.size(),
                               End - Recovered, *Scan.CallStackEntryOffset,
                               CallStackOffsetOf))
          SetupLimit = Recovered;
      }
      // A SysV callback can receive the call-SP word itself by address.
      // MedABI has already separated that local from overflow operands.
      // Do not revive the initializer (or register padding inferred from
      // it) when extending a partial register bank from the setup scan.
      if (HeuristicRegisterTail && TargetArch == Arch::X64 &&
          Format == BinaryFormat::ELF && CI->IsIndirect &&
          CI->StackArgumentSlotBytes && CI->StackArgumentOffsets.empty() &&
          Recovered < ParamRegs.size() && Recovered == CI->Args.size() &&
          Recovered < SetupLimit && Found[Recovered] &&
          !FoundSource[Recovered] &&
          llvm::any_of(
              CI->Args,
              [&](const MedVar &Arg) {
                return Arg.Size == TRI.PointerSize && !Arg.isConst() &&
                       CallStackOffsetOf(Arg) == 0;
              }))
        SetupLimit = Recovered;
      if (SetupConvention && CI->IsIndirect && !KnownImport && !CompleteSetup) {
        // The scan gives such a call its stack arguments, though not the
        // incoming ones a tail jump passes on untouched, which recovery
        // promotes to stack parameters.
        size_t Checked = Recovered;
        if (Convention->RegparmOnlyForInternalCalls) {
          size_t Scanned = 0;
          while (Scanned < Found.size() && Found[Scanned])
            ++Scanned;
          // Nor the words pushed before the call that computes another
          // argument, where recovery finds every word of the list.
          if (Convention->ArgumentsPushed && Recovered > Scanned) {
            Checked = 0;
          } else {
            Recovered = 0;
            while (Recovered < CI->Args.size() &&
                   CI->Args[Recovered].Kind == MedVar::Param &&
                   CI->Args[Recovered].RegOff == kNoParamReg)
              ++Recovered;
            Checked = Recovered;
          }
        }
        for (size_t K = 0; K < Checked; ++K) {
          JoinsSeen.clear();
          if (!SetInFunction(CI->Args[K])) {
            Recovered = K;
            break;
          }
        }
      }
      // An empty list may have rejected the whole clobbered register run.
      const bool EmptyClobberPrefix = HeuristicRegisterTail && Recovered == 0 &&
                                      Required == 0 && !ParamRegs.empty() &&
                                      FoundSource[0] &&
                                      LeftByCall(*FoundSource[0], ParamRegs[0]);
      // The scan below numbers registers in the convention's order, which
      // does not index arguments passed in the callee's own: recovery, which
      // reads the callee's registers, gives such a call all of them, none
      // included (MedCallInfo::ArgumentsInCalleeRegisterOrder).  A Go func
      // value takes RAX, RBX and RCX, and RDX, System V's third, holds its
      // closure.
      const bool CalleeOrder = CI->ArgumentsInCalleeRegisterOrder;
      // Win64's four home positions do not establish an untyped call's
      // arity. The MedIR list includes reaching arguments across blocks;
      // only an observed setup may extend it with another register.
      const bool RequireTailSetup =
          Policy && Policy->RequireIndirectTailSetup && CI->IsIndirect &&
          !KnownImport && !CI->ArgumentsFromPrototype && !SummarizedCallee &&
          !Call.SourceCallHint;
      if (CompleteSetup || EmptyClobberPrefix || CalleeOrder ||
          RequireTailSetup ||
          (SetupConvention
               ? Recovered || TargetLimit < static_cast<size_t>(MaxArgs)
               : !CI->Args.empty())) {
        std::vector<ExprPtr> FromABI;
        FromABI.reserve(Recovered);
        const auto FloatingSignature =
            recoveredFloatingCallArguments(Call, *CI, TargetArch, Format);
        // n32 passes a sign-extended pointer in a full-width GPR. Convert
        // proven pointer operands using the same frame coordinates as
        // loads and stores. Do not project arbitrary 64-bit arguments.
        const unsigned BytePointers =
            hasMIPS32BitAddressIn64BitGPR(TargetArch) && KnownImport &&
                    !Call.SourceCallHint
                ? importBytePointerCount(*Image, CI->TargetAddr, Recovered)
                : 0;
        for (size_t K = 0; K < Recovered; ++K) {
          ExprPtr Arg = K < BytePointers ? memoryAddressExpr(CI->Args[K], false)
                                         : medvarToExpr(CI->Args[K]);
          // The callee reads only the low lane's scalar.
          const uint16_t Read =
              K < CI->ArgReadBytes.size() ? CI->ArgReadBytes[K] : 0;
          if (Read && Arg && Arg->Type && Read < Arg->Type->Size) {
            Arg = HighExpr::makeBinop(NdOp::SUBBYTES, Arg,
                                      HighExpr::makeConst(0, 4));
            Arg->Type = NdType::makeInt(Read, false);
          }
          const bool FloatingLane =
              CI->IntegerRegisterArgCount >= 0 &&
              K >= static_cast<size_t>(CI->IntegerRegisterArgCount) &&
              K - CI->IntegerRegisterArgCount <
                  static_cast<size_t>(
                      std::max(0, CI->FloatingRegisterArgCount));
          if (Read && FloatingLane &&
              (Call.CalleeFloatReturnBytes || FloatingSignature) && Arg &&
              Arg->Type && Arg->Type->Kind == NdTypeKind::Int &&
              Arg->Type->Size == Read)
            Arg =
                HighExpr::makeBitCast(std::move(Arg), NdType::makeFloat(Read));
          if (Ops[CallIdx].X87ArgumentInput && K + 1 == CI->Args.size() &&
              Arg && Arg->Type && Arg->Type->Size == 10 &&
              Arg->Type->Kind != NdTypeKind::Float)
            Arg = HighExpr::makeBitCast(std::move(Arg), NdType::makeFloat(10));
          if (recoveredVariadicVectorArgument(*CI, K, TargetArch, Format) &&
              Arg && Arg->Type && Arg->Type->Size == 16) {
            auto Carrier = NdType::makeInt(16, false);
            Carrier->SourceName = kSourceAArch64Vector128CType;
            Arg = HighExpr::makeBitCast(std::move(Arg), std::move(Carrier));
          }
          FromABI.push_back(std::move(Arg));
        }
        // The register that holds an indirect call's target is no argument
        // (`mov r2, r0; mov r0, r1; blx r2`).
        const MedVar &Target = Ops[CallIdx].Inputs[0];
        auto HoldsTarget = [&](size_t I) {
          const std::optional<MedVar> &Source = FoundSource[I];
          return CI->IsIndirect && !Target.isConst() && Source &&
                 Source->Kind == Target.Kind && Source->Id == Target.Id &&
                 Source->SSAVer == Target.SSAVer;
        };
        size_t End = FromABI.size();
        while (
            !CompleteSetup && !KnownImport && !CalleeOrder &&
            End < SetupLimit && Found[End] &&
            Found[End]->Kind != ExprKind::Undef && !HoldsTarget(End) &&
            (!RequireTailSetup || End >= ParamRegs.size() || FoundSource[End]))
          ++End;
        // COPY transport found by this scan is no fresh argument setup.
        if (HeuristicRegisterTail && End <= ParamRegs.size())
          while (End > std::max(FromABI.size(), Required) &&
                 FoundSource[End - 1] &&
                 LeftByCall(*FoundSource[End - 1], ParamRegs[End - 1]))
            --End;
        for (size_t I = FromABI.size(); I < End; ++I)
          FromABI.push_back(Found[I]);
        // The scan numbers registers in the convention's order, which does
        // not index arguments passed in the callee's own.
        for (size_t I = 0; I < FromABI.size(); ++I)
          if (!CompleteSetup &&
              (!FromABI[I] || FromABI[I]->Kind == ExprKind::Undef) &&
              !(I < Recovered && ReadUnknownArgument::is(CI->Args[I])) &&
              !CI->ArgumentsFromPrototype &&
              !CI->ArgumentsInCalleeRegisterOrder && Found[I] &&
              Found[I]->Kind != ExprKind::Undef)
            FromABI[I] = Found[I];
        if (CI->ArgumentsFromPrototype)
          return FromABI;
        // Recovery lists an indirect call's register runs and then the values
        // it stores for the stack, where a C call gives its leading integer
        // arguments to every argument register before the stack.  A stored
        // value keeps its place only after all of them, so each register
        // recovery left out passes what the machine has in it at the call.
        // The one recovery stopped at because it holds the call's target
        // passes that target (AAPCS skips r3 before a 64-bit stack argument,
        // which frees it for `blx r3`).  Any other passes the value reaching
        // the call in it, a parameter the body only passes on included, or
        // zero where the function has none to name: one it never set and
        // does not take, or one an earlier call left.
        //
        // The stored values are recovery's upper bound, a local at the stack
        // pointer among them, and a conforming call stores an integer for
        // the stack only once the registers are used up.  One register may
        // go unused before it, the bank's last, which an alignment or a
        // composite that does not fit skips; a floating overflow leaves the
        // integer registers alone.  So the stored values are arguments, and
        // take their places, only where every register left out before the
        // last carries a value, or every floating register is taken.  A call
        // that leaves more of them without one keeps its list: its stored
        // values are locals no callee of that convention reads.
        if (CI->IsIndirect && !CI->ArgumentsInCalleeRegisterOrder &&
            CI->IntegerRegisterArgCount >= 0 && CI->VarArgFixedCount < 0 &&
            !(Convention && Convention->StackArgumentsFollowUsedRegisters)) {
          const size_t Integers =
              static_cast<size_t>(CI->IntegerRegisterArgCount);
          const size_t Floating =
              static_cast<size_t>(std::max(0, CI->FloatingRegisterArgCount));
          auto ReachingValue = [&](size_t K) -> ExprPtr {
            MedVar LiveIn;
            JoinsSeen.clear();
            if (ReachingAtCall(ParamRegs[K], LiveIn,
                               /*ParameterAtEntry=*/true) &&
                SetInFunction(LiveIn) && !LeftByCall(LiveIn, ParamRegs[K]))
              if (ExprPtr Value = medvarToExpr(LiveIn);
                  Value && Value->Kind != ExprKind::Undef)
                return Value;
            return nullptr;
          };
          if (Integers < ParamRegs.size() && Integers + Floating < Recovered &&
              Integers <= FromABI.size()) {
            std::vector<ExprPtr> Unset;
            bool OnlyTheLastIsUnused = true;
            for (size_t K = Integers; K < ParamRegs.size(); ++K) {
              ExprPtr Value;
              bool Unused = false;
              if (CI->TargetRegisterArgIdx >= 0 &&
                  K == static_cast<size_t>(CI->TargetRegisterArgIdx) &&
                  !Target.isConst()) {
                Value = medvarToExpr(Target);
                Unused = true;
              } else if (FoundSource[K] && Found[K] &&
                         Found[K]->Kind != ExprKind::Undef) {
                Value = Found[K];
              } else if (!(Value = ReachingValue(K))) {
                Value = HighExpr::makeConst(0, TRI.PointerSize);
                Unused = true;
              }
              if (Unused && K + 1 != ParamRegs.size())
                OnlyTheLastIsUnused = false;
              Unset.push_back(std::move(Value));
            }
            const size_t FloatingBank =
                TRI.floatingParamRegs(Image ? Image->abiFormat()
                                            : BinaryFormat::Unknown)
                    .size();
            if (OnlyTheLastIsUnused ||
                (FloatingBank && Floating >= FloatingBank))
              FromABI.insert(FromABI.begin() +
                                 static_cast<std::ptrdiff_t>(Integers),
                             Unset.begin(), Unset.end());
          }
        }
        // Recovery fills the integer registers a variadic routine that saves
        // its vector registers takes as parameters past those the call sets
        // (MedCallInfo::ZeroFilledIntegerArg).  No value comes in them: as
        // this collection leaves them for such a callee below, they are
        // unknown, which a call of `T f(named, ...)` leaves off and a call
        // by the routine's parameters passes as zero.
        if (VariadicCallee && CI->ZeroFilledIntegerArg >= 0)
          for (size_t K = static_cast<size_t>(CI->ZeroFilledIntegerArg);
               K < static_cast<size_t>(
                       std::max(0, CI->IntegerRegisterArgCount)) &&
               K < FromABI.size();
               ++K)
            FromABI[K] = HighExpr::makeUndef(TRI.PointerSize);
        return BoundKnownCalleeArity(
            std::move(FromABI), CompleteSetup && Convention &&
                                    Convention->RegparmOnlyForInternalCalls &&
                                    CI->IntegerRegisterArgCount > 0 &&
                                    !Call.SourceCallHint);
      }
    }
  }

  if (!Hinted.empty()) {
    // Source ABI operands are authoritative, though a convention may still
    // prefer a scanned value for some of them (MergeScannedArgs); AArch64
    // selector stubs must not replace `_cmd` with the const-0 overwrite
    // placeholder.
    if (Policy && Policy->MergeScannedArgs)
      Policy->MergeScannedArgs(Ctx, Hinted,
                               Ops[CallIdx].SourceCallHint->Signature);
    return MatchOwnSignature(std::move(Hinted));
  }
  Args.clear();
  // A summarized callee fixes this positional register-argument prefix.
  // Preserve its unknown slots, including trailing ones. Only arguments
  // beyond that required prefix may end at the first unrecovered value.
  const int ReadSlots = SummarizedCallee ? Ops[CallIdx].CalleeRegisterArgs : 0;
  // With floating arguments, which follow the register arguments, the
  // summary fixes the whole register prefix: a slot it does not read
  // carries none.
  const bool ExactRegisters =
      SummarizedCallee && Ops[CallIdx].CalleeVectorArgs > 0;
  // A fixed positional summary can observe a stack word beyond a hole.
  // Keep a missing position unknown, not the end of the list. Only a
  // recovered operand beyond it extends End. The writer can discard an
  // unknown only after checking that the callee does not read it.
  const int StackEnd = SummarizedCallee && !ExactRegisters && Convention &&
                               Convention->StackArgumentSummary &&
                               !Convention->StackArgumentsFollowUsedRegisters &&
                               Ops[CallIdx].Opcode == NdOp::CALL &&
                               !Scan.HeaderVariadic && !VariadicCallee &&
                               Ops[CallIdx].CalleeVariadicFrom < 0
                           ? Ops[CallIdx].CalleeStackArgs
                           : 0;
  size_t End = 0;
  for (int K = 0; K < MaxArgs; ++K) {
    if (ExactRegisters && K >= ReadSlots &&
        K < static_cast<int>(ParamRegs.size()))
      continue;
    if (K >= ReadSlots && static_cast<size_t>(K) >= TargetLimit)
      break;
    if (K >= ReadSlots && (!Found[K] || Found[K]->Kind == ExprKind::Undef)) {
      if (K >= static_cast<int>(ParamRegs.size()) && K < StackEnd)
        continue;
      break;
    }
    End = static_cast<size_t>(K) + 1;
  }
  for (size_t K = 0; K < End; ++K) {
    if (ExactRegisters && K >= static_cast<size_t>(ReadSlots) &&
        K < ParamRegs.size())
      continue;
    Args.push_back(Found[K] ? Found[K] : HighExpr::makeUndef(8));
  }
  if (VariadicCallee) {
    const size_t Integers = ParamRegs.size();
    // Then the slots it stores, read as the pass that sized the callee's
    // overflow parameters read them (VariadicStackArguments.h).  A shorter
    // call leaves the rest unset, and va_arg does not read them: no value,
    // which C passes as zero, and leaves off a call of `T f(named, ...)`.
    std::vector<ExprPtr> Stack;
    if (CurMed) {
      indexMedDefinitions();
      for (const detail::StackSlotValue &Slot :
           detail::storedStackArguments(*CurMed, CurBlock, CallIdx, TargetArch,
                                        Format, *EntryStackOffsets)) {
        ExprPtr Value = medvarToExpr(Slot.Value);
        if (Slot.Value.Size > TRI.PointerSize) {
          Value = HighExpr::makeBinop(NdOp::SUBBYTES, Value,
                                      HighExpr::makeConst(Slot.Byte, 4));
          Value->Type = NdType::makeInt(TRI.PointerSize, false);
        }
        Stack.push_back(std::move(Value));
      }
    }
    const bool StoresStackArguments = !Stack.empty();
    const size_t Overflow =
        static_cast<size_t>(std::max(0, VariadicCallee->OverflowCount));
    Stack.resize(std::min(Stack.size(), Overflow));
    while (Stack.size() < Overflow)
      Stack.push_back(HighExpr::makeUndef(TRI.PointerSize));
    // The integer registers the call sets up to the first it leaves unset
    // are arguments, and a named parameter the callee reads is one, though
    // this function only passes its own on.  A register set past that hole
    // is the setup of a later call, which GCC hoists across this one when
    // the callee leaves it alone (-fipa-ra).  Where the call stores a stack
    // argument, every integer register is one, as a scalar goes on the stack
    // only once they are all taken: each may be set on the paths into the
    // call (`lea r8, s; je; mov r8, [x]`), or before an earlier call that
    // leaves it alone.  Where one of them holds nothing the function sets,
    // the store is the caller's own.
    const auto Reaching = [&](size_t K) -> ExprPtr {
      MedVar LiveIn;
      if (!ReachingAtCall(ParamRegs[K], LiveIn, /*ParameterAtEntry=*/true) ||
          LeftByCall(LiveIn, ParamRegs[K]))
        return nullptr;
      JoinsSeen.clear();
      return SetInFunction(LiveIn) ? medvarToExpr(LiveIn) : nullptr;
    };
    const int Named = VariadicCallee->NamedIntegerRegisters;
    std::vector<ExprPtr> Registers(Integers);
    for (size_t K = 0; K < Integers; ++K) {
      if (Found[K] && Found[K]->Kind != ExprKind::Undef)
        Registers[K] = Found[K];
      else if (static_cast<int>(K) < Named)
        Registers[K] = Reaching(K);
    }
    size_t Passed = 0;
    while (Passed < Integers && Registers[Passed])
      ++Passed;
    if (StoresStackArguments && Passed < Integers) {
      std::vector<ExprPtr> Every = Registers;
      bool Complete = true;
      for (size_t K = Passed; K < Integers && Complete; ++K)
        if (!Every[K])
          Complete = static_cast<bool>(Every[K] = Reaching(K));
      if (Complete) {
        Registers = std::move(Every);
        Passed = Integers;
      }
    }
    Args.clear();
    for (size_t K = 0; K < Integers; ++K)
      Args.push_back(K < Passed ? std::move(Registers[K])
                                : HighExpr::makeUndef(TRI.PointerSize));
    // A vector register past the count the call loads (AL) holds what
    // earlier code left there, no argument.
    const int VectorCount = Ops[CallIdx].VariadicVectorCount;
    const auto VectorRegs = TRI.floatingParamRegs(Format);
    for (size_t K = 0; K < VectorRegs.size(); ++K) {
      const uint64_t Vector = VectorRegs[K];
      if (VectorCount >= 0 && K >= static_cast<size_t>(VectorCount)) {
        Args.push_back(HighExpr::makeUndef(sizeof(double)));
        continue;
      }
      std::optional<MedVar> Reaching;
      bool AfterCall = false;
      for (size_t J = CallIdx; J-- > 0 && !Reaching;) {
        const MedOp &Prev = Ops[J];
        if (Prev.Opcode == NdOp::CALL || Prev.Opcode == NdOp::INDIR_CALL) {
          AfterCall = true;
          break;
        }
        if (Prev.Output.Kind == MedVar::Reg && Prev.Output.Size > 0 &&
            Prev.Output.RegOff == Vector)
          Reaching = Prev.Output;
      }
      // A parameter this function only passes on, which its entry holds no
      // copy of, enters as that parameter (detectSummaryVectorParams).
      MedVar LiveIn;
      if (!Reaching && CurMed &&
          detail::reachingRegisterAtBlockEntry(
              *CurMed, CurBlock, Vector, getTargetRegInfo(TargetArch), LiveIn,
              /*ParameterAtEntry=*/!AfterCall, registerWalks()))
        Reaching = LiveIn;
      ExprPtr Value = Reaching ? medvarToExpr(*Reaching)
                               : HighExpr::makeUndef(sizeof(double));
      if (Value && Value->Type && Value->Type->Size > sizeof(double)) {
        Value = HighExpr::makeBinop(NdOp::SUBBYTES, Value,
                                    HighExpr::makeConst(0, 4));
        Value->Type = NdType::makeInt(sizeof(double), false);
      }
      Args.push_back(std::move(Value));
    }
    Args.insert(Args.end(), Stack.begin(), Stack.end());
    return Args;
  }
  // A summarized callee's floating arguments follow its register arguments,
  // before any on the stack, as its parameters do.
  if (ExactRegisters) {
    const MedOp &Call = Ops[CallIdx];
    const size_t First = 1 + static_cast<size_t>(Call.CalleeRegisterArgs);
    const size_t At =
        std::min(Args.size(), static_cast<size_t>(std::max(0, ReadSlots)));
    std::vector<ExprPtr> Vectors;
    for (int K = 0; K < Call.CalleeVectorArgs && First + K < Call.NumInputs;
         ++K)
      Vectors.push_back(CallInput(Call, static_cast<unsigned>(First + K)));
    Args.insert(Args.begin() + static_cast<std::ptrdiff_t>(At), Vectors.begin(),
                Vectors.end());
  }
  return BoundKnownCalleeArity(std::move(Args));
}

std::optional<MedVar>
MedToHighConverter::untouchedParamRegister(uint64_t RegOff) const {
  if (!CurMed)
    return std::nullopt;
  // Any write to the register, or to one of its byte lanes, and any other
  // call that may clobber it, leaves its value at the call undetermined here.
  size_t Calls = 0;
  auto Writes = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff >= RegOff && V.RegOff < RegOff + 8;
  };
  for (const auto &Blk : CurMed->Blocks) {
    for (const auto &Phi : Blk.Phis)
      if (Writes(Phi.Output))
        return std::nullopt;
    for (const auto &Op : Blk.Ops) {
      if (Writes(Op.Output))
        return std::nullopt;
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          ++Calls > 1)
        return std::nullopt;
    }
  }
  if (Calls != 1)
    return std::nullopt;
  for (size_t I = 0; I < CurMed->Params.size(); ++I)
    if (CurMed->Params[I].RegOff == RegOff) {
      MedVar Param = CurMed->Params[I];
      Param.Kind = MedVar::Param;
      Param.Id = static_cast<int>(I);
      return Param;
    }
  return std::nullopt;
}

detail::FunctionLookups *MedToHighConverter::registerWalks() const {
  if (!CurMed)
    return nullptr;
  if (!RegisterWalks)
    RegisterWalks = detail::functionLookups(*CurMed);
  return RegisterWalks.get();
}

bool MedToHighConverter::reachingRegAtBlockEntry(const MedBlock &B,
                                                 uint64_t RegOff,
                                                 MedVar &Out) const {
  return CurMed && detail::reachingRegisterAtBlockEntry(
                       *CurMed, B, RegOff, getTargetRegInfo(TargetArch), Out,
                       /*ParameterAtEntry=*/false, registerWalks());
}

bool MedToHighConverter::isCallArgSetupDef(const MedBlock &CallBlk,
                                           const MedVar &LiveIn,
                                           uint64_t RegOff) {
  if (!CurMed)
    return false;
  const auto *Convention = callArgumentConvention(
      TargetArch, Image ? Image->abiFormat() : BinaryFormat::Unknown);
  for (int PredId : CallBlk.Preds) {
    const MedBlock *Pred = nullptr;
    for (const auto &Blk : CurMed->Blocks)
      if (Blk.Id == PredId) {
        Pred = &Blk;
        break;
      }
    if (!Pred)
      continue;
    for (const auto &Op : llvm::reverse(Pred->Ops)) {
      // The argument of a preceding predicate is not setup for the
      // guarded callback, even if the predicate happened to preserve it.
      if (Convention && Convention->IndirectCallsTakePrecedingSetup &&
          !Op.PreservesCallerSaved &&
          endsCallArgumentSetup(Op, /*RegistersOnly=*/true))
        return false;
      if (Op.Output.Id != LiveIn.Id || Op.Output.SSAVer != LiveIn.SSAVer)
        continue;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
          Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].RegOff == RegOff &&
          Op.Inputs[0].Id == Op.Output.Id &&
          Op.Inputs[0].SSAVer == Op.Output.SSAVer)
        return false;
      return Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == RegOff &&
             Op.Output.Size > 0;
    }
    for (const auto &Phi : Pred->Phis)
      if (Phi.Output.Id == LiveIn.Id && Phi.Output.SSAVer == LiveIn.SSAVer)
        return Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == RegOff &&
               Phi.Output.Size > 0;
  }
  // `lea rcx` before `ja` / `test; jz` sits in a dominating ancestor, not
  // the immediate pred. Leftover r9 from an earlier Find is not a lea.
  const MedOp *Unique = uniqueMedDefinition(LiveIn);
  if (!Unique)
    return false;
  const MedOp *AddressSetup = Unique;
  if (Unique->Opcode == NdOp::COPY && Unique->NumInputs >= 1)
    AddressSetup = uniqueMedDefinition(Unique->Inputs[0]);
  if (!AddressSetup || !isAddressAddOp(*AddressSetup))
    return false;
  if (Unique->Opcode == NdOp::COPY && Unique->NumInputs >= 1 &&
      Unique->Inputs[0].Kind == MedVar::Reg &&
      Unique->Inputs[0].RegOff == RegOff &&
      Unique->Inputs[0].Id == Unique->Output.Id &&
      Unique->Inputs[0].SSAVer == Unique->Output.SSAVer)
    return false;
  return Unique->Output.Kind == MedVar::Reg &&
         Unique->Output.RegOff == RegOff && Unique->Output.Size > 0;
}

int MedToHighConverter::regToArgIdx(uint64_t RegOff) const {
  return getTargetRegInfo(TargetArch)
      .regToArgIdx(RegOff, Image ? Image->abiFormat() : BinaryFormat::Unknown);
}

std::string MedToHighConverter::calleeDisplayName(va_t Target) const {
  if (ResolvedCalleeNames) {
    auto It = ResolvedCalleeNames->find(Target);
    if (It != ResolvedCalleeNames->end())
      return It->second;
  }
  auto Synthetic = [Target] {
    return (kAutoFuncPrefix + llvm::utohexstr(Target)).str();
  };
  auto Usable = [](llvm::StringRef Name) {
    return !Name.empty() && !Name.starts_with(kAutoFuncPrefix);
  };
  if (FuncNames) {
    auto It = FuncNames->find(Target);
    if (It != FuncNames->end() && Usable(It->second))
      return It->second;
  }
  if (Image) {
    if (const Import *Imp = Image->findImportAt(Target);
        Imp && Usable(Imp->Name))
      return Imp->Name;
    const std::string FromImage = Image->getFunctionNameAt(Target);
    if (Usable(FromImage))
      return FromImage;
  }
  return Synthetic();
}

void MedToHighConverter::resolveCalleeNames(
    const std::set<va_t> &Targets, std::map<va_t, std::string> &Names) const {
  if (!Image) {
    for (va_t Target : Targets)
      Names[Target] = calleeDisplayName(Target);
    return;
  }

  // BinaryImage keeps publicly editable metadata vectors, so build these
  // exact-address indexes for this immutable pipeline stage rather than
  // caching them on the image, and only for the targets: an image can hold
  // a hundred thousand symbols.  They choose what calleeDisplayName does: the
  // *first* import at an address, including an empty name, as findImportAt
  // does, then the name getFunctionNameAt gives the function.  The first
  // symbol at a MinGW function's start is often its object's `.text` section
  // symbol, which that name skips.
  std::map<va_t, const Import *> ImportsByIAT;
  for (const Import &Imp : Image->Imports)
    if (Imp.IATAddr && Targets.count(Imp.IATAddr))
      ImportsByIAT.try_emplace(Imp.IATAddr, &Imp);
  std::map<va_t, std::string> ScannedNames;
  if (!ImageFunctionNames)
    ScannedNames = functionNamesAt(*Image, Targets);
  const std::map<va_t, std::string> &ImageNames =
      ImageFunctionNames ? *ImageFunctionNames : ScannedNames;

  auto Usable = [](llvm::StringRef Name) {
    return !Name.empty() && !Name.starts_with(kAutoFuncPrefix);
  };
  for (va_t Target : Targets) {
    if (ResolvedCalleeNames) {
      auto It = ResolvedCalleeNames->find(Target);
      if (It != ResolvedCalleeNames->end()) {
        Names[Target] = It->second;
        continue;
      }
    }
    if (FuncNames) {
      auto It = FuncNames->find(Target);
      if (It != FuncNames->end() && Usable(It->second)) {
        Names[Target] = It->second;
        continue;
      }
    }
    const Import *Imp = nullptr;
    if (auto It = ImportsByIAT.find(Target); It != ImportsByIAT.end())
      Imp = It->second;
    else
      Imp = Image->findImportStubAt(Target);
    if (Imp && Usable(Imp->Name)) {
      Names[Target] = Imp->Name;
      continue;
    }
    // An address no export or symbol names has none of its own.
    const auto FromImage = ImageNames.find(Target);
    Names[Target] = FromImage != ImageNames.end() && Usable(FromImage->second)
                        ? FromImage->second
                        : (kAutoFuncPrefix + llvm::utohexstr(Target)).str();
  }
}

int MedToHighConverter::abiParamIndex(const MedVar &V) const {
  if (!CurMed)
    return V.Kind == MedVar::Param ? V.Id : -1;

  auto SlotByReg = [&](uint64_t RegOff) -> int {
    if (RegOff == kNoParamReg)
      return -1;
    for (size_t I = 0; I < CurMed->Params.size(); ++I)
      if (CurMed->Params[I].RegOff == RegOff)
        return static_cast<int>(I);
    // A position names a parameter only where the function takes its
    // arguments at the platform's positions.  One that takes them in
    // registers of its own (MedFunc::IntegerArgumentRegisters: Go's internal
    // ABI, a write barrier's operands) or on the stack alone
    // (StackArgumentsOnly) has none at a register's position: there RCX's
    // entry value is no `arg0`.
    if (!CurMed->IntegerArgumentRegisters.empty() || CurMed->StackArgumentsOnly)
      return -1;
    const int Idx = regToArgIdx(RegOff);
    if (Idx >= 0 && static_cast<size_t>(Idx) < CurMed->Params.size())
      return Idx;
    return -1;
  };

  if (V.Kind == MedVar::Param) {
    // Register and stack parameters number their ids apart: ARM32's r0 can
    // carry id 8, the same as the ninth argument's stack slot.  An id of the
    // same kind decides first.
    int IdMatch = -1, AnyIdMatch = -1;
    for (size_t I = 0; I < CurMed->Params.size(); ++I) {
      const MedVar &P = CurMed->Params[I];
      if (P.Id < 0 || P.Id != V.Id)
        continue;
      if (V.RegOff != kNoParamReg && P.RegOff == V.RegOff)
        return static_cast<int>(I);
      if (AnyIdMatch < 0)
        AnyIdMatch = static_cast<int>(I);
      if (IdMatch < 0 && (V.RegOff == kNoParamReg) == (P.RegOff == kNoParamReg))
        IdMatch = static_cast<int>(I);
    }
    if (IdMatch >= 0)
      return IdMatch;
    if (AnyIdMatch >= 0)
      return AnyIdMatch;
    const int ByReg = SlotByReg(V.RegOff);
    if (ByReg >= 0)
      return ByReg;
    if (V.Id >= 0 && static_cast<size_t>(V.Id) < CurMed->Params.size())
      return V.Id;
    return -1;
  }

  if (V.Kind == MedVar::Reg)
    return SlotByReg(V.RegOff);
  return -1;
}

} // namespace neverd
