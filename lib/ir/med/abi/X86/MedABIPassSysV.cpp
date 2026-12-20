//===- MedABIPassSysV.cpp - System V callback arguments -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Evidence for integer arguments of untyped System V x86-64 ELF callbacks.
///
//===----------------------------------------------------------------------===//

#include "../MedABIPassDetail.h"

#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedCallingConvDetail.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd {
namespace {

/// An indirect site may select callees with different signatures. A pointer
/// saved from entry, however, reaches the same routine on every iteration.
/// A runtime value in AL rules out a variadic call through that pointer.
bool fixedEntryCallback(const MedOp &Call, const CallbackSetup &Setup) {
  if (Call.VariadicVectorCount != MedOp::NoVectorCount || !Call.CallSiteId ||
      Call.CalleeVariadicFrom >= 0)
    return false;
  const MedVar &Target = Call.Inputs[0];
  if (Target.Kind == MedVar::Param)
    return true;
  if (Target.Kind != MedVar::Reg || !Setup.Entry)
    return false;
  const auto Site = Setup.Definitions.find(Target);
  return !Site.Ambiguous && Site.Block == Setup.Entry && Site.Op &&
         med_calling_conv_detail::isEntryLiveInCopy(*Site.Op, Target.RegOff);
}

/// In `mov rcx, [rdi]; call [rcx + offset]`, the call needs the table
/// pointer in RCX regardless of its arity. Its presence alone cannot
/// establish a preceding argument left clobbered on one path.
bool endsInReceiverTable(const CallbackSetup &Setup) {
  if (Setup.Slots.front() != 0 || Setup.Slots.back() < Setup.Known ||
      Setup.Arguments.back() != *Setup.TargetLoadBase)
    return false;
  const auto Base = Setup.Definitions.find(*Setup.TargetLoadBase);
  return !Base.Ambiguous && Base.Op && Base.Op->Opcode == NdOp::LOAD &&
         Base.Op->NumInputs && Base.Op->Inputs[0] == Setup.Arguments.front();
}

/// Keep the table itself when the preceding slots are complete. Any other
/// established argument still fixes all the positions before it.
size_t loadedCallbackPrefix(const AbiCallContext &C,
                            const CallbackSetup &Setup) {
  const size_t Count = Setup.Arguments.size();
  if (!Setup.TargetLoadBase)
    return Count;
  const MedOp &Call = C.Blk.Ops[C.CallIdx];
  const bool Table = !C.CI.ArgumentsInCalleeRegisterOrder &&
                     Call.CalleeVariadicFrom < 0 && endsInReceiverTable(Setup);
  const size_t End = Count - Table;
  size_t Kept = End;
  while (Kept) {
    const int Slot = Setup.Slots[Kept - 1];
    const MedVar &Arg = Setup.Arguments[Kept - 1];
    if (Slot <= 0 || Slot < Setup.Known || Setup.SetInBlock[Slot] ||
        Arg.Kind != MedVar::Reg || !Setup.Definitions.find(Arg).Phi ||
        !leftOnlyByCallsOnSomeWay(Arg, C.Layout.Registers[Slot],
                                  Setup.Leftovers, Setup.Definitions))
      break;
    --Kept;
  }
  return Kept == End ? Count : Kept;
}

/// The loop back edge brings this very call's clobber back as a possible
/// input. A later scratch write cannot establish the missing argument.
bool carriesOwnClobber(const AbiCallContext &C, const CallbackSetup &Setup,
                       const MedOp &Call, size_t I) {
  const int Slot = Setup.Slots[I];
  const MedVar &Arg = Setup.Arguments[I];
  if (Slot < Setup.Known || Setup.SetInBlock[Slot] || Arg.Kind != MedVar::Reg ||
      Arg.RegOff != C.Layout.Registers[Slot])
    return false;
  const auto Site = Setup.Definitions.find(Arg);
  if (Site.Ambiguous || !Site.Phi || Site.Phi->ExceptionalEntry)
    return false;
  const auto Left = valueLeftByCall(C.Func, Call, Arg.RegOff, Arg.Size, C.TRI,
                                    BinaryFormat::ELF);
  return Left && Left->Kind == MedVar::Reg &&
         Setup.Leftovers.containsForRegister(*Left, Arg.RegOff) &&
         llvm::any_of(Site.Phi->Args,
                      [&](const auto &Arm) { return Arm.second == *Left; });
}

/// One register passes the address of a local at the call SP and another
/// carries its exact initial value. With integer registers still free, the
/// store to that local supplies no additional scalar argument.
bool addressesStoredWord(const AbiCallContext &C, const CallbackSetup &Setup) {
  const MedVar *Word = Setup.StackWord;
  if (!Word || Word->isConst() || Word->Size != C.Layout.SlotBytes ||
      Setup.Arguments.size() >= C.Layout.Registers.size() ||
      !llvm::is_contained(Setup.Arguments, *Word))
    return false;
  return llvm::any_of(Setup.Arguments, [&](const MedVar &Arg) {
    return Arg != *Word && Arg.Size == C.TRI.PointerSize &&
           C.CallStackOffset(Arg) == C.Layout.CallStackBase;
  });
}

CallbackBounds boundCallback(const AbiCallContext &C,
                             const CallbackSetup &Setup) {
  CallbackBounds Bounds{loadedCallbackPrefix(C, Setup)};
  const MedOp &Call = C.Blk.Ops[C.CallIdx];
  // Go func values use their own register order. A locally loaded target
  // still needs a complete suffix, but AL carries no vector count there.
  if (C.CI.ArgumentsInCalleeRegisterOrder || !fixedEntryCallback(Call, Setup))
    return Bounds;
  for (size_t I = 0; I < Bounds.RegisterCount; ++I)
    if (carriesOwnClobber(C, Setup, Call, I))
      return {I};
  Bounds.StackWordIsLocal = addressesStoredWord(C, Setup);
  return Bounds;
}

} // namespace

extern const AbiCallPolicy SysVElfAbiCallPolicy;
const AbiCallPolicy SysVElfAbiCallPolicy = {
    .TheArch = Arch::X64,
    .Format = BinaryFormat::ELF,
    .BoundCallback = boundCallback,
};

} // namespace neverd
