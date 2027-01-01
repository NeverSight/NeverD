//===- MedCallingConvTests.cpp - MedIR calling convention tests ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/low/LowStackOffsets.h"
#include "../../../lib/ir/med/abi/MedABIPassDetail.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/SourceCallTypeHint.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GuardedZeroSelect.h"
#include "neverd/ir/low/RetainedCallReads.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/MedSwitchNorm.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/X86/X86AddressIndex.h"
#include "neverd/libc/StackProbeIndex.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/IR/Dominators.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/PromoteMemToReg.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <tuple>

namespace neverd {
// Internal parameter detector shared by the calling-convention pass.
void detectFPParams(
    MedFunc &Func, const MedBlock &Entry, const TargetRegInfo &TRI,
    const std::map<std::pair<uint64_t, uint16_t>, int> &RegVarMap,
    Arch TargetArch, BinaryFormat TargetFormat);
} // namespace neverd

namespace {

using namespace neverd;
using med_calling_conv_detail::computeForwardValueClosure;
using med_calling_conv_detail::containsValue;
using med_calling_conv_detail::detectCdeclStackParams;
using med_calling_conv_detail::findFirstUseSize;
using med_calling_conv_detail::liveInOnlyFeedsScratch;

MedVar reg(int Id, int SSAVer, uint16_t Size, uint64_t RegOff, Arch TheArch) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.Id = Id;
  V.SSAVer = SSAVer;
  V.Size = Size;
  V.RegOff = RegOff;
  V.TheArch = TheArch;
  return V;
}

MedVar temp(int Id, int SSAVer, uint16_t Size, Arch TheArch) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.SSAVer = SSAVer;
  V.Size = Size;
  V.TheArch = TheArch;
  return V;
}

MedOp unary(NdOp Opcode, MedVar Output, MedVar Input) {
  MedOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  Op.addInput(Input);
  return Op;
}

MedOp binary(NdOp Opcode, MedVar Output, MedVar Left, MedVar Right) {
  MedOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  Op.addInput(Left);
  Op.addInput(Right);
  return Op;
}

void addLiveIn(MedBlock &Entry, const MedVar &LiveIn) {
  Entry.Ops.push_back(unary(NdOp::COPY, LiveIn, LiveIn));
}

TEST(MedCallABI, FixedImportCanInitializeAReservedWord) {
  enum class Change {
    None,
    UnknownImport,
    DelayedImport,
    PatchedImport,
    MissingContract,
    MoreArguments,
    Pointer,
    MissingLoad,
    WrongSlot,
    WrongInput,
    WrongPop,
    Partial,
    PrecedingRead,
    Atomic,
    ExtraUse,
    Incomplete,
    Unwind
  };
  for (Change C : {Change::None, Change::UnknownImport, Change::DelayedImport,
                   Change::PatchedImport, Change::MissingContract,
                   Change::MoreArguments, Change::Pointer, Change::MissingLoad,
                   Change::WrongSlot, Change::WrongInput, Change::WrongPop,
                   Change::Partial, Change::PrecedingRead, Change::Atomic,
                   Change::ExtraUse, Change::Incomplete, Change::Unwind}) {
    SCOPED_TRACE(static_cast<int>(C));
    constexpr Arch A = Arch::X86;
    BinaryImage Image;
    Image.Arch = A;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    Import Imported;
    Imported.Name = "GetStdHandle";
    Imported.IATAddr = 0x2000;
    Imported.IsDelayImport = C == Change::DelayedImport;
    if (C == Change::PatchedImport)
      Image.BytePatchRanges.emplace_back(Imported.IATAddr + 1, 1);
    if (C != Change::UnknownImport)
      Image.Imports.push_back(Imported);
    MedFunc F;
    F.Entry = 0x1000;
    F.CompleteLiftCoverage = C != Change::Incomplete;
    MedBlock &Entry = F.Blocks.emplace_back();
    Entry.Id = 0;
    Entry.StartAddr = F.Entry;
    if (C == Change::Unwind)
      Entry.ExceptionalSuccs.emplace_back();
    auto &Ops = Entry.Ops;
    auto SP = [](int Version) {
      return reg(1, Version, 4, x86reg::RSP, Arch::X86);
    };
    const MedVar ECX = reg(2, 0, 4, x86reg::RCX, A);
    const MedVar EBP = reg(3, 0, 4, x86reg::RBP, A);
    const MedVar EAX = reg(4, 1, 4, x86reg::RAX, A);
    const MedVar Arg = temp(5, 1, 4, A);
    const MedVar Address = temp(6, 1, 4, A);
    const MedVar Word = MedVar::makeConst(4, 4);
    addLiveIn(Entry, SP(0));
    addLiveIn(Entry, ECX);
    addLiveIn(Entry, EBP);
    Ops.push_back(binary(NdOp::INT_SUB, SP(1), SP(0), Word));
    Ops.push_back(binary(NdOp::STORE, {}, SP(1), EBP));
    Ops.push_back(binary(NdOp::INT_SUB, SP(2), SP(1), Word));
    Ops.push_back(binary(NdOp::STORE, {}, SP(2), ECX));
    Ops.push_back(binary(NdOp::INT_SUB, SP(3), SP(2), Word));
    Ops.push_back(
        binary(NdOp::STORE, {}, SP(3),
               C == Change::Pointer ? SP(2) : MedVar::makeConst(1, 4)));
    Ops.push_back(
        binary(NdOp::INT_ADD, Address, SP(3), MedVar::makeConst(0, 4)));
    if (C != Change::MissingLoad)
      Ops.push_back(unary(NdOp::LOAD, Arg, Address));
    auto Call = binary(NdOp::INDIR_CALL, EAX, MedVar::makeConst(0x2000, 4),
                       C == Change::WrongInput ? EBP : Arg);
    auto Signature = std::make_shared<FixedIntegerCallArguments>();
    Signature->Parameters.push_back(
        {SourceABICarrierKind::Stack, 0, C == Change::WrongSlot ? 8 : 4, 4});
    if (C != Change::MissingContract)
      Call.IntegerCallSignature = Signature;
    Call.CalleeStackArgs = C == Change::MoreArguments ? 2 : 1;
    Call.CalleeRegisterArgs = Call.CalleeVectorArgs = 0;
    Ops.push_back(Call);
    Ops.push_back(
        binary(NdOp::INT_ADD, SP(4), SP(3),
               C == Change::WrongPop ? MedVar::makeConst(8, 4) : Word));
    if (C == Change::PrecedingRead)
      Ops.push_back(unary(NdOp::LOAD, temp(7, 1, 4, A), SP(2)));
    auto Result = EAX;
    if (C == Change::Partial)
      Result.Size = 1;
    Ops.push_back(binary(NdOp::STORE, {}, SP(4), Result));
    if (C == Change::Atomic)
      Ops.back().MemoryOrdering = NdMemoryOrdering::Release;
    if (C == Change::ExtraUse)
      Ops.push_back(unary(NdOp::COPY, temp(8, 1, 4, A), ECX));
    med_calling_conv_detail::dropReservingPushes(F, &Image);
    EXPECT_EQ(llvm::any_of(Ops,
                           [&](const MedOp &Op) {
                             return Op.Opcode == NdOp::STORE &&
                                    Op.Inputs[1] == ECX;
                           }),
              C != Change::None && C != Change::ExtraUse);
    EXPECT_EQ(llvm::any_of(Ops,
                           [&](const MedOp &Op) {
                             return med_calling_conv_detail::isEntryLiveInCopy(
                                 Op, x86reg::RCX);
                           }),
              C != Change::None);
  }
}

TEST(MedCallABI, EntryWordMayEscapeOnlyAfterACompleteOverwrite) {
  enum class Before { None, Publish, Load, Partial, Call, Atomic, OtherUse };
  for (Before Action :
       {Before::None, Before::Publish, Before::Load, Before::Partial,
        Before::Call, Before::Atomic, Before::OtherUse}) {
    SCOPED_TRACE(static_cast<int>(Action));
    MedFunc F;
    F.Entry = 0x1000;
    MedBlock &Entry = F.Blocks.emplace_back();
    Entry.Id = 0;
    Entry.StartAddr = F.Entry;
    auto &Ops = Entry.Ops;
    const MedVar ECX = reg(1, 0, 4, x86reg::RCX, Arch::X86);
    const MedVar SP = reg(2, 0, 4, x86reg::RSP, Arch::X86);
    const MedVar Slot = reg(2, 1, 4, x86reg::RSP, Arch::X86);
    const MedVar Lower = reg(2, 2, 4, x86reg::RSP, Arch::X86);
    const MedVar Address = temp(3, 1, 4, Arch::X86);
    const auto Four = MedVar::makeConst(4, 4);
    addLiveIn(Entry, SP);
    addLiveIn(Entry, ECX);
    Ops.push_back(binary(NdOp::INT_SUB, Slot, SP, Four));
    Ops.back().Addr = F.Entry;
    Ops.push_back(binary(NdOp::STORE, {}, Slot, ECX));
    Ops.back().Addr = F.Entry;
    Ops.push_back(binary(NdOp::INT_SUB, Lower, Slot, Four));
    Ops.push_back(binary(NdOp::STORE, {}, Lower, MedVar::makeConst(42, 4)));
    Ops.push_back(binary(NdOp::INT_ADD, Address, Lower, Four));
    const auto Publish = binary(NdOp::STORE, {}, Lower, Address);
    if (Action == Before::Publish)
      Ops.push_back(Publish);
    if (Action == Before::Load)
      Ops.push_back(unary(NdOp::LOAD, temp(4, 1, 1, Arch::X86), Address));
    if (Action == Before::Call)
      Ops.push_back(unary(NdOp::CALL, {}, MedVar::makeConst(0x1234, 4)));
    Ops.push_back(
        binary(NdOp::STORE, {}, Address,
               MedVar::makeConst(1, Action == Before::Partial ? 1 : 4)));
    if (Action == Before::Atomic)
      Ops.back().MemoryOrdering = NdMemoryOrdering::Release;
    Ops.push_back(Publish);
    if (Action == Before::OtherUse)
      Ops.push_back(unary(NdOp::COPY, temp(5, 1, 4, Arch::X86), ECX));
    med_calling_conv_detail::dropReservingPushes(F);
    EXPECT_EQ(llvm::any_of(Ops,
                           [&](const MedOp &Op) {
                             return Op.Opcode == NdOp::STORE &&
                                    Op.Inputs[1] == ECX;
                           }),
              Action != Before::None && Action != Before::OtherUse);
    EXPECT_EQ(llvm::any_of(Ops,
                           [&](const MedOp &Op) {
                             return med_calling_conv_detail::isEntryLiveInCopy(
                                 Op, x86reg::RCX);
                           }),
              Action != Before::None);
  }
}

TEST(MedCallABI, OnlyACompleteStateSaveInitializesTheReservedWord) {
  enum class Save { Plain, Segmented, Ordered, BadId, Partial, Narrow, Reads };
  for (Save S : {Save::Plain, Save::Segmented, Save::Ordered, Save::BadId,
                 Save::Partial, Save::Narrow, Save::Reads}) {
    SCOPED_TRACE(static_cast<int>(S));
    MedFunc F;
    F.Entry = 0x1000;
    MedBlock &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = F.Entry;
    const auto SP = reg(1, 0, 4, x86reg::RSP, Arch::X86);
    const auto Slot = reg(1, 1, 4, x86reg::RSP, Arch::X86);
    const auto ECX = reg(2, 0, 4, x86reg::RCX, Arch::X86);
    addLiveIn(B, SP);
    addLiveIn(B, ECX);
    B.Ops.push_back(binary(NdOp::INT_SUB, Slot, SP, MedVar::makeConst(4, 4)));
    B.Ops.push_back(binary(NdOp::STORE, {}, Slot, ECX));
    const auto Address = temp(3, 1, 4, Arch::X86);
    B.Ops.push_back(binary(NdOp::INT_ADD, Address, Slot,
                           MedVar::makeConst(S == Save::Partial, 4)));
    const auto Linear = temp(5, 1, 8, Arch::X86);
    B.Ops.push_back(unary(NdOp::INT_ZEXT, Linear, Address));
    const auto Id = S == Save::Reads ? Intrinsic::Ldmxcsr : Intrinsic::Stmxcsr;
    MedOp Op = binary(NdOp::INTRINSIC, {},
                      MedVar::makeConst(unsigned(Id), S == Save::BadId ? 1 : 2),
                      S == Save::Narrow ? Address : Linear);
    if (S == Save::Segmented)
      Op.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    if (S == Save::Ordered)
      Op.MemoryOrdering = NdMemoryOrdering::Release;
    B.Ops.push_back(Op);
    B.Ops.push_back(unary(NdOp::LOAD, temp(4, 1, 4, Arch::X86), Slot));
    med_calling_conv_detail::dropReservingPushes(F);
    EXPECT_EQ(
        llvm::any_of(B.Ops,
                     [](const MedOp &O) { return O.Opcode == NdOp::STORE; }),
        S != Save::Plain);
  }
}

TEST(MedCallABI, ACalledInitializerMustWriteBeforeAnyAliasingRead) {
  enum class Body {
    Fills,
    Missing,
    Reads,
    PastArgs,
    Short,
    Ordered,
    Unwind,
    ChangedPointer,
    Unsupported
  };
  for (Body Kind :
       {Body::Fills, Body::Missing, Body::Reads, Body::PastArgs, Body::Short,
        Body::Ordered, Body::Unwind, Body::ChangedPointer, Body::Unsupported}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    BinaryImage Image;
    Image.Arch = Arch::X86;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    LowFunc Callee;
    Callee.Entry = 0x2000;
    LowBlock &Entry = Callee.Blocks.emplace_back();
    Entry.Id = 0;
    Entry.StartAddr = Callee.Entry;
    Entry.EndAddr = Callee.Entry + 16;
    if (Kind == Body::Unwind)
      Entry.ExceptionalSuccs.emplace_back();
    if (Kind == Body::Unsupported)
      Callee.UnsupportedInstructionAddresses.push_back(Callee.Entry);
    auto Emit = [&](NdOp Code, NdVar Out, std::initializer_list<NdVar> Inputs) {
      LowOp &Op = Entry.Ops.emplace_back();
      Op.Addr = Entry.StartAddr + Entry.Ops.size() - 1;
      Op.Opcode = Code;
      Op.Output = Out;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
    };
    const auto ESP = NdVar::reg(x86reg::RSP, 4);
    const auto Address = NdVar::reg(x86reg::RDX, 4);
    const auto Pointer = NdVar::reg(x86reg::RAX, 4);
    const auto Data = NdVar::reg(x86reg::RCX, 4);
    Emit(NdOp::INT_ADD, Address, {ESP, NdVar::cst(4, 4)});
    Emit(NdOp::LOAD, Pointer, {Address});
    if (Kind == Body::Reads)
      Emit(NdOp::LOAD, Data, {Pointer});
    Emit(NdOp::INT_ADD, Address,
         {ESP, NdVar::cst(Kind == Body::PastArgs ? 12 : 8, 4)});
    Emit(NdOp::LOAD, Data, {Address});
    if (Kind == Body::ChangedPointer)
      Emit(NdOp::COPY, Pointer, {Data});
    Emit(NdOp::STORE, {},
         {Pointer, Kind == Body::Short ? NdVar::cst(1, 2) : Data});
    if (Kind == Body::Ordered)
      Entry.Ops.back().MemoryOrdering = NdMemoryOrdering::Release;
    Emit(NdOp::RETURN, {}, {});

    MedFunc F;
    F.Entry = 0x1000;
    MedBlock &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = F.Entry;
    const auto SP = [](int I) { return reg(1, I, 4, x86reg::RSP, Arch::X86); };
    const auto EAX = reg(2, 0, 4, x86reg::RAX, Arch::X86);
    addLiveIn(B, SP(0));
    addLiveIn(B, EAX);
    const auto Push = [&](int I, MedVar V) {
      const auto Word = MedVar::makeConst(4, 4);
      B.Ops.push_back(binary(NdOp::INT_SUB, SP(I), SP(I - 1), Word));
      B.Ops.back().Addr = F.Entry + I;
      B.Ops.push_back(binary(NdOp::STORE, {}, SP(I), V));
      B.Ops.back().Addr = F.Entry + I;
    };
    Push(1, EAX);
    Push(2, MedVar::makeConst(10, 4));
    Push(3, SP(1));
    B.Ops.push_back(unary(NdOp::CALL, {}, MedVar::makeConst(Callee.Entry, 4)));
    B.Ops.push_back(unary(NdOp::LOAD, temp(3, 1, 4, Arch::X86), SP(1)));
    std::map<va_t, const LowFunc *> Bodies;
    if (Kind != Body::Missing)
      Bodies.emplace(Callee.Entry, &Callee);
    med_calling_conv_detail::dropReservingPushes(F, &Image, false, &Bodies);
    EXPECT_EQ(llvm::any_of(B.Ops,
                           [&](const MedOp &Op) {
                             return Op.Opcode == NdOp::STORE &&
                                    Op.Inputs[1] == EAX;
                           }),
              Kind != Body::Fills);
  }
}

TEST(MedCallABI, CallerCleanupDoesNotBoundWhatTheCalleeReads) {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  LowFunc Leaf;
  Leaf.Entry = 0x2000;
  auto &B = Leaf.Blocks.emplace_back();
  B.Id = 0;
  B.StartAddr = Leaf.Entry;
  B.EndAddr = Leaf.Entry + 5;
  const auto ESP = NdVar::reg(x86reg::RSP, 4);
  const auto Offset = NdVar::tmp(0x10000, 4);
  const auto Address = NdVar::tmp(0x10008, 8);
  const auto Value = NdVar::reg(x86reg::RAX, 4);
  auto Emit = [&](NdOp Code, NdVar Output,
                  std::initializer_list<NdVar> Inputs) {
    auto &Op = B.Ops.emplace_back();
    Op.Opcode = Code;
    Op.Addr = Leaf.Entry;
    Op.Output = Output;
    for (const auto &V : Inputs)
      Op.addInput(V);
  };
  Emit(NdOp::INT_ADD, Offset, {ESP, NdVar::cst(4, 4)});
  Emit(NdOp::INT_ZEXT, Address, {Offset});
  Emit(NdOp::LOAD, Value, {Address});
  Emit(NdOp::RETURN, {}, {Value});
  B.Ops.back().Addr += 4;
  std::map<va_t, const LowFunc *> Bodies{{Leaf.Entry, &Leaf}};
  auto Bound = [&](int64_t Bytes = 4) {
    return usesOnlyStackArguments(Image, Bodies, Leaf.Entry, Bytes);
  };
  EXPECT_TRUE(Bound());
  B.Ops[0].Inputs[1] = NdVar::cst(5, 4);
  EXPECT_FALSE(Bound());
  EXPECT_TRUE(Bound(8));
  B.Ops[0].Inputs[1] = NdVar::cst(0, 4);
  EXPECT_FALSE(Bound());
  B.Ops[0].Inputs[1] = NdVar::cst(4, 4);
  B.Ops[2].Inputs[0] = NdVar::reg(x86reg::RBP, 4);
  EXPECT_FALSE(Bound());
  B.Ops[2].Inputs[0] = Address;
  B.Ops[2].MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  EXPECT_FALSE(Bound());
  B.Ops[2].MemoryAddressSpace = NdMemoryAddressSpace::Default;
  B.Ops.back().Inputs[0] = ESP;
  EXPECT_FALSE(Bound());
  B.Ops.back().Inputs[0] = Value;
  EXPECT_TRUE(Bound());
  B.Ops[0].Output = Value;
  EXPECT_FALSE(Bound());
  B.Ops[0].Output = Offset;

  // The callee also pushes a word and calls itself. Recursion must never
  // spend a saved return address as an argument or lose track of ESP.
  B.Ops.pop_back();
  const auto Word = NdVar::cst(4, 4);
  Emit(NdOp::INT_SUB, ESP, {ESP, Word});
  Emit(NdOp::STORE, {}, {ESP, Value});
  Emit(NdOp::CALL, Value, {NdVar::cst(Leaf.Entry, 4)});
  Emit(NdOp::INT_ADD, ESP, {ESP, Word});
  Emit(NdOp::RETURN, {}, {Value});
  for (size_t I = 3; I < B.Ops.size(); ++I)
    B.Ops[I].Addr += I - 2;
  B.EndAddr = B.Ops.back().Addr + 1;
  EXPECT_TRUE(Bound());
  EXPECT_FALSE(Bound(8));
  B.Ops[5].Inputs[0] = NdVar::cst(0x3000, 4);
  EXPECT_FALSE(Bound());
  B.Ops[5].Inputs[0] = NdVar::cst(Leaf.Entry, 4);
  B.Ops[6].Inputs[1] = NdVar::cst(0, 4);
  EXPECT_FALSE(Bound());
  B.Ops[6].Inputs[1] = Word;
  EXPECT_TRUE(Bound());
  Leaf.CalleePopBytes = 4;
  EXPECT_FALSE(Bound());
}

TEST(MedCallABI, PushedWordNeedsSeparateProofAtCxxSavedESP) {
  for (const int Registration : {-12, -24}) {
    for (const int Delta : {-8, -4, 0}) {
      SCOPED_TRACE(Registration);
      SCOPED_TRACE(Delta);
      MedFunc F;
      F.Entry = 0x1000;
      auto &EH = F.ExceptionMetadata.emplace();
      EH.Encoding = ExceptionEncoding::X86CxxFuncInfo;
      EH.Registration.emplace().RegistrationOffset = Registration;
      auto &Entry = F.Blocks.emplace_back();
      Entry.Id = 0;
      Entry.StartAddr = F.Entry;
      auto &Ops = Entry.Ops;
      const auto SP = [](int Version) {
        return reg(2, Version, 4, x86reg::RSP, Arch::X86);
      };
      const auto ECX = reg(1, 0, 4, x86reg::RCX, Arch::X86);
      addLiveIn(Entry, SP(0));
      addLiveIn(Entry, ECX);
      // Entry ESP is one word above EBP. Allocate down to the registration
      // and push the candidate word immediately below it or farther down.
      Ops.push_back(binary(NdOp::INT_SUB, SP(1), SP(0),
                           MedVar::makeConst(4 - Registration - Delta, 4)));
      Ops.push_back(
          binary(NdOp::INT_SUB, SP(2), SP(1), MedVar::makeConst(4, 4)));
      Ops.back().Addr = F.Entry + 3;
      Ops.push_back(binary(NdOp::STORE, {}, SP(2), ECX));
      Ops.back().Addr = F.Entry + 3;
      Ops.push_back(binary(NdOp::STORE, {}, SP(2), MedVar::makeConst(1, 4)));
      Ops.back().Addr = F.Entry + 4;
      med_calling_conv_detail::dropReservingPushes(F);
      EXPECT_EQ(llvm::any_of(Ops,
                             [&](const MedOp &Op) {
                               return Op.Opcode == NdOp::STORE &&
                                      Op.Inputs[1] == ECX;
                             }),
                Delta == 0);
    }
  }
}

TEST(MedCallABI, LinuxSyscallSelectorArithmeticRespectsItsWidth) {
  struct Case {
    uint16_t Bytes;
    uint64_t Left, Right;
    size_t Count;
  };
  // Both narrow additions wrap to AArch64 mq_open (180, four arguments).
  // The unwrapped byte sum is close_range (436, three arguments); using
  // it would silently discard mq_open's fourth input.
  for (const auto &C : {Case{1, 200, 236, 5}, Case{4, 0xFFFFFFF0, 196, 5},
                        Case{8, 0xFFFFFFF0, 196, 7}}) {
    SCOPED_TRACE(C.Bytes);
    constexpr Arch A = Arch::AArch64;
    BinaryImage Image;
    Image.Arch = A;
    Image.Format = BinaryFormat::ELF;
    Image.ELFMetadata.emplace();
    Import Imported;
    Imported.Name = "syscall";
    Imported.IATAddr = 0x2000;
    Image.Imports.push_back(std::move(Imported));
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    auto &Block = F.Blocks.front();
    Block.Id = 0;
    const auto Sum = temp(100, 0, C.Bytes, A);
    Block.Ops.push_back(binary(NdOp::INT_ADD, Sum,
                               MedVar::makeConst(C.Left, C.Bytes),
                               MedVar::makeConst(C.Right, C.Bytes)));
    const auto Registers = getTargetRegInfo(A).integerParamRegs(Image.Format);
    Block.Ops.push_back(unary(C.Bytes == 8 ? NdOp::COPY : NdOp::INT_ZEXT,
                              reg(0, 1, 8, Registers[0], A), Sum));
    for (unsigned I = 1; I < Registers.size(); ++I)
      Block.Ops.push_back(unary(NdOp::COPY, reg(I, 1, 8, Registers[I], A),
                                MedVar::makeConst(10 + I, 8)));
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Output = reg(0, 2, 8, Registers[0], A);
    Call.addInput(MedVar::makeConst(0x2000, 8));
    Block.Ops.push_back(std::move(Call));
    recoverCallAbi(F, A, {{0x2000, "syscall"}}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    EXPECT_EQ(F.CallInfos.front().Args.size(), C.Count);
  }
}

TEST(MedCallABI, BodyCopiesRetainEveryWideCallOperand) {
  for (unsigned Count : {1u, 2u, 3u, 6u, 7u, 65u}) {
    SCOPED_TRACE(Count);
    MedFunc Function;
    Function.Blocks.resize(1);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    std::vector<MedVar> Expected;
    for (unsigned I = 0; I < Count; ++I) {
      const auto Value =
          MedVar::makeConst(0x4000 + 16 * I, I % 2 ? 4 : 8,
                            I ? ConstantAddressProvenance::DataAddress
                              : ConstantAddressProvenance::CodeAddress,
                            0x2000 + 8 * I);
      Call.addInput(Value);
      Expected.push_back(Value);
    }
    Function.Blocks[0].Ops.push_back(std::move(Call));
    const MedFunc Copy = Function;
    const MedFunc Moved = std::move(Function);
    for (const MedFunc *Body : {&Copy, &Moved}) {
      const auto &Kept = Body->Blocks[0].Ops[0];
      ASSERT_EQ(Kept.NumInputs, Count);
      ASSERT_GE(Kept.Inputs.size(), Count);
      for (unsigned I = 0; I < Count; ++I)
        EXPECT_EQ(Kept.Inputs[I], Expected[I]);
    }
  }
}

TEST(MedCallABI, ASecondCallMustTakeTheSameVersionOfTheCallbackResult) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  auto &Text = Image.Segments.emplace_back();
  Text.VA = 0x1000;
  Text.Size = 0x100;
  Text.Flags = SegmentFlags::Executable | SegmentFlags::Readable;
  const auto Target = reg(1, 0, 8, x86reg::RDX, Arch::X64);
  const auto Result = reg(2, 1, 8, x86reg::RAX, Arch::X64);
  const auto Copy = reg(3, 1, 8, x86reg::RCX, Arch::X64);
  const auto Final = reg(2, 2, 8, x86reg::RAX, Arch::X64);
  const auto Callee = MedVar::makeConst(0x1080, 8);

  MedFunc F;
  F.Entry = Text.VA;
  F.ForwardsArguments = true;
  auto &B = F.Blocks.emplace_back();
  B.Id = 0;
  B.StartAddr = F.Entry;
  B.EndAddr = F.Entry + 12;
  B.Ops = {unary(NdOp::INDIR_CALL, Result, Target),
           unary(NdOp::COPY, Copy, Result), unary(NdOp::CALL, Final, Callee),
           unary(NdOp::RETURN, {}, Final)};
  EXPECT_TRUE(forwardsIndirectly(F, Image));
  for (auto Arg : {Result, Copy}) {
    // Copy propagation can replace the register passed to the consumer.
    auto &Call = B.Ops[2];
    Call = binary(NdOp::CALL, Final, Callee, Arg);
    EXPECT_TRUE(forwardsIndirectly(F, Image));
    --Call.Inputs[1].SSAVer;
    EXPECT_FALSE(forwardsIndirectly(F, Image));
    Call.Inputs[1] = Arg;
    Call.Inputs[1].Size = 4;
    EXPECT_FALSE(forwardsIndirectly(F, Image));
    Call.Inputs[1] = Arg;
    Call.Inputs[1].RegOff = x86reg::RDX;
    EXPECT_FALSE(forwardsIndirectly(F, Image));
  }
  B.Ops[2] = binary(NdOp::CALL, Final, Callee, Copy);
  --B.Ops[1].Inputs[0].SSAVer;
  EXPECT_FALSE(forwardsIndirectly(F, Image));
  B.Ops[1].Inputs[0] = Result;
  B.Ops[2].addInput(Target);
  EXPECT_FALSE(forwardsIndirectly(F, Image));
}

TEST(MedCallABI, OnlyTheReturnPathCanReuseAnArgumentRegister) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  const auto Target = reg(1, 0, 8, x86reg::RDX, Arch::X64);
  const auto Result = reg(2, 1, 8, x86reg::RAX, Arch::X64);
  const auto Final = reg(2, 2, 8, x86reg::RAX, Arch::X64);
  const auto Value = temp(3, 1, 8, Arch::X64);
  const auto Scratch = reg(4, 1, 8, x86reg::RCX, Arch::X64);
  MedFunc F;
  F.Entry = 0x1000;
  F.ForwardsArguments = true;
  auto &B = F.Blocks.emplace_back();
  B.Id = 0;
  B.StartAddr = F.Entry;
  B.EndAddr = F.Entry + 16;
  B.Ops = {unary(NdOp::INDIR_CALL, Result, Target),
           unary(NdOp::LOAD, Value, MedVar::makeConst(0x2000, 8)),
           unary(NdOp::COPY, Scratch, Value),
           binary(NdOp::INT_ADD, Final, Result, Scratch),
           unary(NdOp::RETURN, {}, Final)};
  EXPECT_TRUE(forwardsIndirectly(F, Image));
  F.ForwardsArguments = false;
  EXPECT_FALSE(forwardsIndirectly(F, Image));
  F.ForwardsArguments = true;
  B.ExceptionalSuccs.emplace_back();
  EXPECT_FALSE(forwardsIndirectly(F, Image));
  B.ExceptionalSuccs.clear();
  B.Succs.push_back(B.Id);
  B.Preds.push_back(B.Id);
  EXPECT_FALSE(forwardsIndirectly(F, Image));
  B.Succs.clear();
  B.Preds.clear();
  std::rotate(B.Ops.begin(), B.Ops.begin() + 1, B.Ops.begin() + 3);
  EXPECT_FALSE(forwardsIndirectly(F, Image));
}

TEST(MedCallABI, AGuardedLoadReusesAnArgumentOnlyOnTheReturnPath) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  const auto Target = reg(1, 0, 8, x86reg::RDX, Arch::X64);
  const auto Result = reg(2, 1, 8, x86reg::RAX, Arch::X64);
  const auto Added = reg(2, 2, 8, x86reg::RAX, Arch::X64);
  const auto Final = reg(2, 3, 8, x86reg::RAX, Arch::X64);
  const auto Sign = temp(3, 1, 1, Arch::X64);
  const auto Value = temp(4, 1, 8, Arch::X64);
  const auto Scratch = reg(5, 1, 8, x86reg::RCX, Arch::X64);
  MedFunc F;
  F.Entry = 0x1000;
  F.ForwardsArguments = true;
  F.Blocks.resize(3);
  auto &Call = F.Blocks[0], &Done = F.Blocks[1], &Step = F.Blocks[2];
  Call.Id = 7;
  Step.Id = 11;
  Done.Id = 13;
  Call.StartAddr = F.Entry;
  Call.EndAddr = Step.StartAddr = F.Entry + 7;
  Step.EndAddr = Done.StartAddr = F.Entry + 17;
  Done.EndAddr = F.Entry + 18;
  Call.Succs = {Done.Id, Step.Id};
  Step.Preds = {Call.Id};
  Step.Succs = {Done.Id};
  Done.Preds = {Call.Id, Step.Id};
  Call.Ops = {
      unary(NdOp::INDIR_CALL, Result, Target),
      binary(NdOp::INT_SLESS, Sign, Result, MedVar::makeConst(0, 8)),
      binary(NdOp::COND_BR, {}, MedVar::makeConst(Done.StartAddr, 8), Sign)};
  Step.Ops = {unary(NdOp::LOAD, Value, MedVar::makeConst(0x2000, 8)),
              unary(NdOp::COPY, Scratch, Value),
              binary(NdOp::INT_ADD, Added, Result, Scratch)};
  Done.Phis.push_back({Final, {{Call.Id, Result}, {Step.Id, Added}}});
  Done.Ops = {unary(NdOp::RETURN, {}, Final)};
  EXPECT_TRUE(forwardsIndirectly(F, Image));
  const auto Entry = reg(5, 0, 8, x86reg::RCX, Arch::X64);
  const auto Joined = reg(5, 2, 8, x86reg::RCX, Arch::X64);
  Done.Phis.push_back({Joined, {{Call.Id, Entry}, {Step.Id, Scratch}}});
  EXPECT_TRUE(forwardsIndirectly(F, Image));
  const auto Reject = [&](auto Mutate) {
    auto Other = F;
    Mutate(Other.Blocks[0], Other.Blocks[1], Other.Blocks[2]);
    return !forwardsIndirectly(Other, Image);
  };
  EXPECT_TRUE(Reject([](auto &A, auto &, auto &) { A.Preds.push_back(17); }));
  EXPECT_TRUE(Reject(
      [](auto &A, auto &B, auto &) { A.Phis.push_back(B.Phis.back()); }));
  EXPECT_TRUE(Reject(
      [](auto &, auto &B, auto &) { B.Role = MedBlockRole::HandlerResume; }));
  EXPECT_TRUE(Reject(
      [](auto &, auto &, auto &C) { C.ExceptionalPreds.emplace_back(); }));
  EXPECT_TRUE(Reject([](auto &A, auto &, auto &C) {
    C.Ops.insert(C.Ops.begin(), A.Ops.front());
  }));
  EXPECT_TRUE(Reject(
      [](auto &A, auto &, auto &C) { A.Ops.insert(A.Ops.begin(), C.Ops[1]); }));
  F.ModuleAnalysisRoots.insert(Step.StartAddr);
  EXPECT_FALSE(forwardsIndirectly(F, Image));
}

TEST(MedCallABI, CallbackTableAddressDoesNotReplaceTheActualFirstArgument) {
  for (Arch A : {Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (bool Explicit : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << int(A) << ':' << int(Format) << ':' << Explicit);
        const auto &TRI = getTargetRegInfo(A);
        const auto Layout = TRI.integerArgumentLayout(Format);
        ASSERT_FALSE(Layout.Registers.empty());
        BinaryImage Image;
        Image.Arch = A;
        Image.Format = Format;
        MedFunc F;
        F.Entry = 0x1000;
        F.Blocks.resize(1);
        auto &B = F.Blocks[0];
        B.Id = 0;
        const auto Object = MedVar::makeConst(0x5000, TRI.PointerSize);
        const auto Table = temp(1, 0, TRI.PointerSize, A);
        const auto Slot = temp(2, 0, TRI.PointerSize, A);
        const auto Target = temp(3, 0, TRI.PointerSize, A);
        B.Ops.push_back(unary(NdOp::LOAD, Table, Object));
        B.Ops.push_back(
            binary(NdOp::INT_ADD, Slot, Table,
                   MedVar::makeConst(TRI.PointerSize, TRI.PointerSize)));
        B.Ops.push_back(unary(NdOp::LOAD, Target, Slot));
        if (Explicit)
          B.Ops.push_back(unary(
              NdOp::COPY, reg(4, 1, TRI.PointerSize, Layout.Registers[0], A),
              MedVar::makeConst(8, TRI.PointerSize)));
        auto Call =
            unary(NdOp::INDIR_CALL,
                  reg(5, 1, TRI.PointerSize, TRI.IntReturnReg, A), Target);
        Call.Addr = F.Entry + 16;
        B.Ops.push_back(Call);
        recoverCallAbi(F, A, {}, &Image);
        ASSERT_EQ(F.CallInfos.size(), 1u);
        if (!Explicit) {
          // A table's address is no evidence that the first argument register
          // actually holds it, for any slot offset.
          EXPECT_TRUE(F.CallInfos[0].Args.empty());
          continue;
        }
        ASSERT_FALSE(F.CallInfos[0].Args.empty());
        const auto &First = F.CallInfos[0].Args[0];
        ASSERT_TRUE(First.isConst()) << First.display();
        EXPECT_EQ(First.ConstVal, 8u);
      }
}

TEST(MedCallABI, VirtualSlotKeepsItsPhysicalReceiverIncludingSlotZero) {
  for (Arch A : {Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (unsigned SlotOffset : {0u, 8u})
        for (bool Propagated : {false, true})
          for (bool Clobbered : {false, true}) {
            SCOPED_TRACE(testing::Message()
                         << int(A) << ':' << int(Format) << ':' << SlotOffset
                         << ':' << Propagated << ':' << Clobbered);
            const auto &TRI = getTargetRegInfo(A);
            const auto Layout = TRI.integerArgumentLayout(Format);
            ASSERT_FALSE(Layout.Registers.empty());
            BinaryImage Image;
            Image.Arch = A;
            Image.Format = Format;
            MedFunc F;
            F.Entry = 0x1000;
            F.Blocks.resize(2);
            F.Blocks[0].Id = 0;
            F.Blocks[0].Succs = {1};
            auto &B = F.Blocks[1];
            B.Id = 1;
            B.Preds = {0};
            const auto Physical =
                reg(1, 1, TRI.PointerSize, Layout.Registers[0], A);
            const auto Object =
                Propagated ? temp(7, 1, TRI.PointerSize, A) : Physical;
            if (Propagated)
              F.Blocks[0].Ops.push_back(
                  unary(NdOp::LOAD, Object,
                        MedVar::makeConst(0x6000, TRI.PointerSize)));
            F.Blocks[0].Ops.push_back(
                unary(NdOp::COPY, Physical,
                      Propagated ? Object
                                 : MedVar::makeConst(0x5000, TRI.PointerSize)));
            const auto Table = temp(2, 0, TRI.PointerSize, A);
            const auto Slot = temp(3, 0, TRI.PointerSize, A);
            const auto Target = temp(4, 0, TRI.PointerSize, A);
            B.Ops.push_back(unary(NdOp::LOAD, Table, Object));
            if (SlotOffset)
              B.Ops.push_back(
                  binary(NdOp::INT_ADD, Slot, Table,
                         MedVar::makeConst(SlotOffset, TRI.PointerSize)));
            B.Ops.push_back(
                unary(NdOp::LOAD, Target, SlotOffset ? Slot : Table));
            if (Clobbered) {
              auto Earlier = unary(
                  NdOp::CALL, reg(5, 1, TRI.PointerSize, TRI.IntReturnReg, A),
                  MedVar::makeConst(0x8000, TRI.PointerSize));
              Earlier.Addr = F.Entry + 12;
              B.Ops.push_back(Earlier);
            }
            auto Call =
                unary(NdOp::INDIR_CALL,
                      reg(6, 2, TRI.PointerSize, TRI.IntReturnReg, A), Target);
            Call.Addr = F.Entry + 16;
            B.Ops.push_back(Call);
            recoverCallAbi(F, A, {}, &Image);
            ASSERT_FALSE(F.CallInfos.empty());
            const auto &Args = F.CallInfos.back().Args;
            if (Clobbered) {
              // Other ABI evidence may forward the earlier call's result;
              // it must never resurrect the old receiver from the table load.
              for (const auto &Arg : Args) {
                EXPECT_NE(Arg, Object);
                EXPECT_FALSE(Arg.isConst() && Arg.ConstVal == 0x5000);
              }
            } else {
              ASSERT_FALSE(Args.empty());
              // Win64 can already follow the predecessor's exact COPY.
              if (Args[0].isConst())
                EXPECT_EQ(Args[0].ConstVal, 0x5000u);
              else
                EXPECT_EQ(Args[0], Object);
            }
          }
}

TEST(MedCallABI, PropagatedVirtualReceiverRequiresEveryPhysicalPath) {
  enum class Scenario {
    OnePath,
    SamePaths,
    DifferentPath,
    MissingPath,
    PartialWrite,
    InterveningCall,
    ExceptionalEntry,
    IndependentEntry,
    LoopCall,
    Exhausted
  };
  for (Arch A : {Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (unsigned SlotOffset : {0u, 8u})
        for (bool Reverse : {false, true})
          for (Scenario S :
               {Scenario::OnePath, Scenario::SamePaths, Scenario::DifferentPath,
                Scenario::MissingPath, Scenario::PartialWrite,
                Scenario::InterveningCall, Scenario::ExceptionalEntry,
                Scenario::IndependentEntry, Scenario::LoopCall,
                Scenario::Exhausted}) {
            SCOPED_TRACE(testing::Message()
                         << int(A) << ':' << int(Format) << ':' << SlotOffset
                         << ':' << Reverse << ':' << int(S));
            const auto &TRI = getTargetRegInfo(A);
            const auto Layout = TRI.integerArgumentLayout(Format);
            MedFunc F;
            F.Entry = 0x1000;
            F.Blocks.resize(4);
            for (int I = 0; I < 4; ++I) {
              F.Blocks[I].Id = I;
              F.Blocks[I].StartAddr = F.Entry + I * 32;
            }
            const auto Object = temp(1, 1, TRI.PointerSize, A);
            const auto Physical =
                reg(2, 1, TRI.PointerSize, Layout.Registers[0], A);
            F.Blocks[0].Ops.push_back(
                unary(NdOp::LOAD, Object,
                      MedVar::makeConst(0x6000, TRI.PointerSize)));
            F.Blocks[0].Succs = S == Scenario::OnePath ? std::vector<int>{1}
                                                       : std::vector<int>{1, 2};
            for (int I : {1, 2}) {
              auto &B = F.Blocks[I];
              if (I == 2 && S == Scenario::OnePath)
                continue;
              B.Preds = {0};
              B.Succs = {3};
              if (I == 2 && S == Scenario::MissingPath)
                continue;
              auto Written = Physical;
              Written.SSAVer = I;
              const auto Other = temp(8, 1, TRI.PointerSize, A);
              if (I == 2 && S == Scenario::DifferentPath)
                B.Ops.push_back(
                    unary(NdOp::LOAD, Other,
                          MedVar::makeConst(0x7000, TRI.PointerSize)));
              B.Ops.push_back(unary(
                  NdOp::COPY, Written,
                  I == 2 && S == Scenario::DifferentPath ? Other : Object));
            }
            auto &B = F.Blocks[3];
            B.Preds = S == Scenario::OnePath ? std::vector<int>{1}
                                             : std::vector<int>{1, 2};
            if (S == Scenario::LoopCall) {
              B.Preds.push_back(3);
              B.Succs = {3};
            }
            if (Reverse)
              std::reverse(B.Preds.begin(), B.Preds.end());
            if (S == Scenario::ExceptionalEntry)
              B.ExceptionalPreds.emplace_back(0, B.StartAddr,
                                              ExceptionalEdgeKind::CxxCleanup);
            if (S == Scenario::IndependentEntry)
              F.ModuleAnalysisRoots.insert(B.StartAddr);
            const auto Table = temp(3, 1, TRI.PointerSize, A);
            const auto Slot = temp(4, 1, TRI.PointerSize, A);
            const auto Target = temp(5, 1, TRI.PointerSize, A);
            B.Ops.push_back(unary(NdOp::LOAD, Table, Object));
            if (SlotOffset)
              B.Ops.push_back(
                  binary(NdOp::INT_ADD, Slot, Table,
                         MedVar::makeConst(SlotOffset, TRI.PointerSize)));
            B.Ops.push_back(
                unary(NdOp::LOAD, Target, SlotOffset ? Slot : Table));
            if (S == Scenario::PartialWrite)
              B.Ops.push_back(unary(NdOp::COPY,
                                    reg(6, 1, 1, Layout.Registers[0], A),
                                    MedVar::makeConst(0, 1)));
            if (S == Scenario::InterveningCall)
              B.Ops.push_back(unary(
                  NdOp::CALL, {}, MedVar::makeConst(0x8000, TRI.PointerSize)));
            B.Ops.push_back(unary(NdOp::INDIR_CALL, {}, Target));
            const MedBlockIdIndex Blocks(F);
            size_t Work = S == Scenario::Exhausted
                              ? 0
                              : limits::ir::kMedABIVirtualReceiverWorkBudget;
            const auto Result =
                vtableCallObject(F, B, static_cast<int>(B.Ops.size()) - 1,
                                 Target, TRI, Layout, Format, Blocks, Work);
            if (S == Scenario::OnePath || S == Scenario::SamePaths) {
              ASSERT_TRUE(Result);
              EXPECT_EQ(*Result, Object);
            } else {
              EXPECT_FALSE(Result);
            }
          }
}

TEST(MedCallABI, AnIndirectCallRecordsTheSlotOfEachNarrowStackValue) {
  // `sub rsp, 18h`, then -O0 code stores two int stack arguments into the low
  // halves of their eight-byte System V slots, `mov [rsp], r11d` and
  // `mov [rsp+8], r10d`, before `call rax`. The values are four bytes wide
  // but eight bytes apart.
  const Arch A = Arch::X64;
  const auto &TRI = getTargetRegInfo(A);
  BinaryImage Image;
  Image.Arch = A;
  Image.Format = BinaryFormat::ELF;
  MedFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(1);
  auto &B = F.Blocks[0];
  B.Id = 0;
  const auto EntrySp = reg(1, 0, 8, TRI.StackPointer, A);
  const auto Sp = reg(1, 1, 8, TRI.StackPointer, A);
  B.Ops.push_back(
      binary(NdOp::INT_SUB, Sp, EntrySp, MedVar::makeConst(0x18, 8)));
  const auto G = temp(2, 0, 4, A), H = temp(3, 0, 4, A);
  B.Ops.push_back(unary(NdOp::COPY, G, MedVar::makeConst(7, 4)));
  B.Ops.push_back(unary(NdOp::COPY, H, MedVar::makeConst(9, 4)));
  auto Store = [&](const MedVar &Address, const MedVar &Value) {
    MedOp Op;
    Op.Opcode = NdOp::STORE;
    Op.addInput(Address);
    Op.addInput(Value);
    B.Ops.push_back(Op);
  };
  Store(Sp, G);
  const auto Second = temp(4, 0, 8, A);
  B.Ops.push_back(binary(NdOp::INT_ADD, Second, Sp, MedVar::makeConst(8, 8)));
  Store(Second, H);
  auto Call = unary(NdOp::INDIR_CALL, reg(5, 1, 8, TRI.IntReturnReg, A),
                    temp(6, 0, 8, A));
  Call.Addr = F.Entry + 16;
  B.Ops.push_back(Call);
  recoverCallAbi(F, A, {}, &Image);
  ASSERT_EQ(F.CallInfos.size(), 1u);
  const auto &CI = F.CallInfos[0];
  ASSERT_GE(CI.IntegerRegisterArgCount, 0);
  ASSERT_GE(CI.FloatingRegisterArgCount, 0);
  const size_t First = static_cast<size_t>(CI.IntegerRegisterArgCount +
                                           CI.FloatingRegisterArgCount);
  ASSERT_EQ(CI.Args.size(), First + 2);
  EXPECT_EQ(CI.Args[First].Id, G.Id) << CI.Args[First].display();
  EXPECT_EQ(CI.Args[First + 1].Id, H.Id) << CI.Args[First + 1].display();
  EXPECT_EQ(CI.StackArgumentOffsets, (std::vector<int64_t>{0, 8}));
  EXPECT_EQ(CI.StackArgumentSlotBytes, 8);
}

TEST(MedCallABI, SyntheticSubregisterViewsPreserveTheReachingWholeArgument) {
  enum class Case {
    Siblings,
    TempSource,
    ConstantSource,
    CopiedConstant,
    ChangedConstant,
    ActualSlice,
    NewInstruction,
    DifferentSource,
    PartialWrite,
    Barrier
  };
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (Case C :
           {Case::Siblings, Case::TempSource, Case::ConstantSource,
            Case::CopiedConstant, Case::ChangedConstant, Case::ActualSlice,
            Case::NewInstruction, Case::DifferentSource, Case::PartialWrite,
            Case::Barrier}) {
        SCOPED_TRACE(std::to_string(static_cast<int>(A)) + "/" +
                     std::to_string(static_cast<int>(Format)) + "/" +
                     std::to_string(static_cast<int>(C)));
        const auto &TRI = getTargetRegInfo(A);
        const auto Layout = TRI.integerArgumentLayout(Format);
        ASSERT_FALSE(Layout.Registers.empty());
        const uint64_t ArgReg = Layout.Registers.front();
        const uint16_t Width = TRI.FullRegWidth;
        BinaryImage Image;
        Image.Arch = A;
        Image.Format = Format;
        Image.Bits = Width == 8 ? Bitness::Bits64 : Bitness::Bits32;
        MedFunc F;
        F.Entry = 0x1000;
        F.Name = "alias_argument";
        F.ReturnType = NdType::makeInt(Width);
        MedVar Source = reg(200, 1, Width, TRI.CalleeSaveRegs.back(), A);
        if (C == Case::TempSource)
          Source = temp(200, 1, Width, A);
        if (C == Case::ConstantSource || C == Case::ChangedConstant ||
            C == Case::CopiedConstant)
          Source = MedVar::makeConst(0x4020, Width,
                                     ConstantAddressProvenance::DataAddress);
        MedVar Full = reg(201, 1, Width, ArgReg, A);
        MedBlock B;
        B.Id = 0;
        B.StartAddr = F.Entry;
        B.EndAddr = F.Entry + 16;
        // `lea` computes the address into a temporary, copies the constant
        // on to the register, and syncs the low bytes from the temporary.
        MedVar Address = temp(205, 1, Width, A);
        if (C == Case::CopiedConstant)
          B.Ops.push_back(unary(NdOp::COPY, Address, Source));
        B.Ops.push_back(unary(NdOp::COPY, Full, Source));
        B.Ops.back().Addr = F.Entry;
        B.Ops.back().OriginSeq = 0;
        if (C == Case::Barrier) {
          MedOp O;
          O.Opcode = NdOp::CALL;
          O.Addr = F.Entry;
          O.addInput(MedVar::makeConst(0x3000, Width));
          B.Ops.push_back(O);
        }
        if (C == Case::PartialWrite) {
          MedVar Byte = reg(210, 1, 1, ArgReg + 1, A);
          B.Ops.push_back(unary(NdOp::COPY, Byte, MedVar::makeConst(7, 1)));
          B.Ops.back().Addr = F.Entry;
          B.Ops.back().OriginSeq = 1;
        }
        for (uint16_t Size = 1; Size < Width; Size *= 2) {
          MedVar Alias = reg(220 + Size, 1, Size, ArgReg, A);
          MedVar Input = C == Case::CopiedConstant ? Address : Source;
          if (C == Case::DifferentSource && Size == 1)
            ++Input.SSAVer;
          if (C == Case::ChangedConstant && Size == 1)
            ++Input.ConstVal;
          B.Ops.push_back(
              binary(NdOp::SUBBYTES, Alias, Input, MedVar::makeConst(0, 4)));
          B.Ops.back().Addr = F.Entry + (C == Case::NewInstruction ? 4 : 0);
          B.Ops.back().OriginSeq = C == Case::ActualSlice ? 2 : -1;
        }
        MedOp Call;
        Call.Opcode = NdOp::CALL;
        Call.Output = temp(250, 1, Width, A);
        Call.Addr = F.Entry + 8;
        Call.addInput(MedVar::makeConst(0x2000, Width));
        B.Ops.push_back(Call);
        F.Blocks.push_back(B);
        std::map<va_t, int> RegArity{{0x2000, 1}}, TotalArity{{0x2000, 1}};
        recoverCallAbi(F, A, {{0x2000, "callee"}}, &Image, &RegArity,
                       &TotalArity);
        ASSERT_FALSE(F.CallInfos.empty());
        const auto &CI = F.CallInfos.back();
        ASSERT_EQ(CI.TargetAddr, 0x2000u);
        ASSERT_EQ(CI.Args.size(), 1u);
        // SSA syncs a low register where an instruction reads it, so the
        // whole write the sync mirrors may be an earlier instruction's.
        const bool Whole = C == Case::Siblings || C == Case::TempSource ||
                           C == Case::ConstantSource ||
                           C == Case::CopiedConstant ||
                           C == Case::NewInstruction;
        EXPECT_EQ(CI.Args.front().Size, Whole ? Width : Width / 2);
        if (Whole) {
          // The temporary the sync reads holds the copied constant.
          const MedVar &Value = C == Case::CopiedConstant ? Address : Source;
          EXPECT_EQ(CI.Args.front().Kind, Value.Kind);
          EXPECT_EQ(CI.Args.front().Id, Value.Id);
          EXPECT_EQ(CI.Args.front().SSAVer, Value.SSAVer);
        }
      }
}

TEST(MedCallingConvValueFlow, VectorParameterBanksRespectTheImageABI) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      const auto &TRI = getTargetRegInfo(A);
      MedFunc F;
      F.Entry = 0x1000;
      F.Blocks.resize(1);
      auto &B = F.Blocks.front();
      B.Id = 0;
      B.StartAddr = F.Entry;
      std::map<std::pair<uint64_t, uint16_t>, int> Vars;
      for (unsigned I = 0; I != 10; ++I) {
        const auto V =
            reg(100 + I, 0, 16, TRI.VecRegBase + I * TRI.VecRegStride, A);
        addLiveIn(B, V);
        Vars[{V.RegOff, V.Size}] = V.Id;
      }
      // Reading every incoming vector exposes the bank boundary. Win64's
      // prologue saves of XMM6/XMM7 are not additional parameter slots;
      // those same registers remain genuine arguments under SysV.
      for (unsigned I = 0; I != 10; ++I) {
        const auto V =
            reg(100 + I, 0, 16, TRI.VecRegBase + I * TRI.VecRegStride, A);
        B.Ops.push_back(
            binary(NdOp::STORE, {},
                   MedVar::makeConst(0x4000 + 16 * I, TRI.PointerSize), V));
      }
      detectFPParams(F, B, TRI, Vars, A, Format);
      // Win64 passes floating arguments in its four positional slots; i386
      // in XMM0-XMM2 under System V, XMM0-XMM3 on Darwin and XMM0-XMM5 with
      // __vectorcall.
      unsigned Expected = 8;
      if (A == Arch::X64 && Format == BinaryFormat::COFF)
        Expected = 4;
      else if (A == Arch::X86)
        Expected = Format == BinaryFormat::ELF     ? 3
                   : Format == BinaryFormat::MachO ? 4
                                                   : 6;
      ASSERT_EQ(F.Params.size(), Expected);
      for (unsigned I = 0; I != Expected; ++I)
        EXPECT_EQ(F.Params[I].RegOff, TRI.VecRegBase + I * TRI.VecRegStride);
    }
}

TEST(MedABIPass, IndirectFPSetupUsesOnlyTheTargetArgumentBank) {
  for (Arch A : {Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      const auto &TRI = getTargetRegInfo(A);
      BinaryImage Image;
      Image.Arch = A;
      Image.Format = Format;
      Image.Bits = TRI.PointerSize == 8 ? Bitness::Bits64 : Bitness::Bits32;
      MedFunc F;
      F.Entry = 0x1000;
      F.CC = *callingConventionOf(A, Format);
      F.Blocks.resize(1);
      auto &B = F.Blocks.front();
      B.Id = 0;
      B.StartAddr = F.Entry;
      for (unsigned I = 0; I != 10; ++I) {
        const auto V =
            reg(100 + I, 1, 8, TRI.VecRegBase + I * TRI.VecRegStride, A);
        auto Op = unary(NdOp::COPY, V, MedVar::makeConst(I + 1, 8));
        Op.Addr = F.Entry + 4 * I;
        B.Ops.push_back(Op);
      }
      MedOp Call;
      Call.Opcode = NdOp::INDIR_CALL;
      Call.Addr = F.Entry + 40;
      Call.addInput(temp(200, 1, TRI.PointerSize, A));
      B.Ops.push_back(Call);
      recoverCallAbi(F, A, {}, &Image);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      const unsigned Expected =
          A == Arch::X64 && Format == BinaryFormat::COFF ? 4 : 8;
      ASSERT_EQ(Args.size(), Expected);
      for (unsigned I = 0; I != Expected; ++I)
        EXPECT_EQ(Args[I].RegOff, TRI.VecRegBase + I * TRI.VecRegStride);
    }
}

TEST(MedABIPass, ForwardedFPParametersRequireAnUnclobberedEntryPath) {
  constexpr Arch A = Arch::AArch64;
  constexpr va_t Callee = 0x2000;
  const auto &TRI = getTargetRegInfo(A);
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  const std::map<va_t, std::string> Names{{Callee, "scalar_callee"}};
  const std::map<va_t, int> FPArity{{Callee, 2}};
  const std::map<va_t, std::vector<uint64_t>> FPRegs{{Callee, {FP[0], FP[1]}}};
  const std::map<va_t, std::map<uint64_t, uint16_t>> FPWidths{
      {Callee, {{FP[0], 4}, {FP[1], 8}}}};
  enum class Path {
    Entry,
    Linear,
    PriorCall,
    PredecessorCall,
    Join,
    Exception,
    IntrinsicStore,
    PredecessorStore
  };
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (Path P : {Path::Entry, Path::Linear, Path::PriorCall,
                   Path::PredecessorCall, Path::Join, Path::Exception,
                   Path::IntrinsicStore, Path::PredecessorStore}) {
      SCOPED_TRACE(static_cast<unsigned>(P));
      BinaryImage Image;
      Image.Arch = A;
      Image.Format = Format;
      MedFunc F;
      F.Entry = 0x1000;
      F.CC = *callingConventionOf(A, Image.Format);
      const bool Separate = P == Path::Linear || P == Path::PredecessorCall ||
                            P == Path::Join || P == Path::PredecessorStore;
      F.Blocks.resize(Separate ? 2 : 1);
      for (size_t I = 0; I < F.Blocks.size(); ++I)
        F.Blocks[I].Id = I;
      auto &Entry = F.Blocks.front();
      auto &Block = F.Blocks.back();
      if (Separate) {
        Entry.Succs = {Block.Id};
        Block.Preds = {Entry.Id};
      }
      if (P == Path::Join)
        Block.Preds.push_back(Block.Id);
      if (P == Path::Exception)
        Block.ExceptionalPreds.push_back(
            {1, 0x1004, ExceptionalEdgeKind::CxxCleanup});
      if (P == Path::PriorCall || P == Path::PredecessorCall) {
        MedOp Prior;
        Prior.Opcode = NdOp::CALL;
        Prior.Addr = 0x1004;
        Prior.CallSiteId = 1;
        Prior.addInput(MedVar::makeConst(0x3000, 8));
        Entry.Ops.push_back(Prior);
      }
      if (P == Path::IntrinsicStore || P == Path::PredecessorStore) {
        MedOp Store;
        Store.Opcode = NdOp::INTRINSIC;
        Store.Output = temp(30, 0, 8, A);
        Store.addInput(
            MedVar::makeConst(unsigned(Intrinsic::A64_StoreWriteback), 2));
        Store.addInput(MedVar::makeConst(0x6000, 8));
        Store.addInput(MedVar::makeConst(0xf8008420, 4));
        Store.addInput(MedVar::makeConst(0, 8));
        Entry.Ops.push_back(Store);
      }
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = 0x1010;
      Call.CallSiteId = 2;
      Call.addInput(MedVar::makeConst(Callee, 8));
      Block.Ops.push_back(Call);
      std::map<va_t, int> RegArity{{Callee, 0}}, TotalArity{{Callee, 0}};
      recoverCallAbi(F, A, Names, &Image, &RegArity, &TotalArity, &FPArity,
                     nullptr, &FPRegs, nullptr, nullptr, nullptr, nullptr,
                     nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                     &FPWidths);
      const auto *Info = F.findCall(Block.Id, Block.Ops.size() - 1);
      ASSERT_NE(Info, nullptr);
      const bool Incoming = P == Path::Entry || P == Path::Linear ||
                            P == Path::IntrinsicStore ||
                            P == Path::PredecessorStore;
      // The callee reads both lanes on every path. An incomplete reaching
      // proof forbids promoting entry parameters; it cannot erase inputs
      // from this independently known signature.
      ASSERT_EQ(Info->Args.size(), 2u);
      EXPECT_EQ(Info->ArgReadBytes, (std::vector<uint16_t>{4, 8}));
      if (Incoming) {
        ASSERT_EQ(F.Params.size(), 2u);
        EXPECT_EQ(Info->Args[0].Kind, MedVar::Param);
        EXPECT_EQ(Info->Args[1].Kind, MedVar::Param);
        EXPECT_EQ(F.FPParamScalarBytes.at(FP[0]), 4u);
        EXPECT_EQ(F.FPParamScalarBytes.at(FP[1]), 8u);
      } else {
        for (const auto &Argument : Info->Args)
          EXPECT_EQ(Argument.Kind, MedVar::Unspecified);
        EXPECT_TRUE(F.FPParamScalarBytes.empty());
        for (const auto &Parameter : F.Params)
          EXPECT_FALSE(TRI.isVectorReg(Parameter.RegOff));
      }
    }
}

TEST(MedABIPass, ForwardedFPLanesKeepEveryPathsReadIndependentOfBlockOrder) {
  constexpr Arch A = Arch::AArch64;
  const auto &TRI = getTargetRegInfo(A);
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Reverse);
      BinaryImage Image;
      Image.Arch = A;
      Image.Format = Format;
      MedFunc F;
      F.Entry = 0x1000;
      F.CC = *callingConventionOf(A, Image.Format);
      F.Blocks.resize(3);
      F.Blocks[0].Id = 0;
      F.Blocks[0].Succs = {1, 2};
      for (unsigned I = 1; I <= 2; ++I) {
        auto &Block = F.Blocks[I];
        Block.Id = I;
        Block.Preds = {0};
        MedOp Call;
        Call.Opcode = NdOp::CALL;
        Call.CallSiteId = I;
        Call.Addr = 0x1000 + 16 * I;
        Call.addInput(MedVar::makeConst(0x2000 + 16 * I, 8));
        Block.Ops.push_back(Call);
      }
      if (Reverse)
        std::swap(F.Blocks[1], F.Blocks[2]);
      std::map<va_t, int> Reg{{0x2010, 0}, {0x2020, 0}}, Total = Reg;
      const std::map<va_t, int> Arity{{0x2010, 1}, {0x2020, 1}};
      const std::map<va_t, std::vector<uint64_t>> Registers{{0x2010, {FP[0]}},
                                                            {0x2020, {FP[0]}}};
      const std::map<va_t, std::map<uint64_t, uint16_t>> Widths{
          {0x2010, {{FP[0], 4}}}, {0x2020, {{FP[0], 8}}}};
      recoverCallAbi(F, A, {}, &Image, &Reg, &Total, &Arity, nullptr,
                     &Registers, nullptr, nullptr, nullptr, nullptr, nullptr,
                     nullptr, nullptr, nullptr, nullptr, nullptr, &Widths);
      ASSERT_EQ(F.Params.size(), 1u);
      EXPECT_EQ(F.Params[0].Size, 8u);
      EXPECT_EQ(F.FPParamScalarBytes.at(FP[0]), 8u);
      ASSERT_EQ(F.TypedParams.size(), 1u);
      ASSERT_TRUE(F.TypedParams[0].Type);
      EXPECT_EQ(F.TypedParams[0].Type->Size, 8u);
      ASSERT_EQ(F.CallInfos.size(), 2u);
      for (const auto &Info : F.CallInfos) {
        ASSERT_EQ(Info.ArgReadBytes.size(), 1u);
        EXPECT_EQ(Info.ArgReadBytes[0], Info.TargetAddr == 0x2010 ? 4u : 8u);
      }
    }
}

TEST(MedABIPass, ScalarFloatingDeclarationRequiresCompleteIndependentWidths) {
  for (Arch A : {Arch::X64, Arch::AArch64}) {
    const auto &TRI = getTargetRegInfo(A);
    const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
    MedOp Op;
    Op.Opcode = NdOp::CALL;
    Op.Output = reg(3, 1, 16, TRI.FPReturnReg, A);
    Op.CalleeFloatReturnBytes = 4;
    MedCallInfo Info;
    Info.Args = {reg(1, 0, 16, FP[0], A), reg(2, 0, 16, FP[1], A)};
    Info.IntegerRegisterArgCount = 0;
    Info.FloatingRegisterArgCount = 2;
    Info.ArgReadBytes = {8, 4};
    const auto Valid =
        recoveredFloatingCallArguments(Op, Info, A, BinaryFormat::COFF);
    ASSERT_TRUE(Valid);
    EXPECT_EQ(Valid->ReturnBytes, 4u);
    EXPECT_EQ(Valid->ParameterBytes, (std::vector<uint16_t>{8, 4}));
    auto Incomplete = Info;
    Incomplete.ArgReadBytes[1] = 0;
    EXPECT_FALSE(
        recoveredFloatingCallArguments(Op, Incomplete, A, BinaryFormat::COFF));
    Incomplete = Info;
    Incomplete.VarArgFixedCount = 1;
    EXPECT_FALSE(
        recoveredFloatingCallArguments(Op, Incomplete, A, BinaryFormat::COFF));
    Incomplete = Info;
    Incomplete.IntegerRegisterArgCount = 1;
    EXPECT_FALSE(
        recoveredFloatingCallArguments(Op, Incomplete, A, BinaryFormat::COFF));
    Incomplete = Info;
    Incomplete.Args[0].Size = 4;
    EXPECT_FALSE(
        recoveredFloatingCallArguments(Op, Incomplete, A, BinaryFormat::COFF));
    Op.Output.RegOff = TRI.IntReturnReg;
    EXPECT_FALSE(
        recoveredFloatingCallArguments(Op, Info, A, BinaryFormat::COFF));
  }
}

TEST(MedABIPass, ScalarFPResultPromotionPreservesExistingDefinitions) {
  for (Arch A : {Arch::X64, Arch::AArch64}) {
    const auto &TRI = getTargetRegInfo(A);
    MedFunc Original;
    Original.Blocks.resize(1);
    auto &Block = Original.Blocks.front();
    Block.Id = 0;
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.CallSiteId = 1;
    Call.Output = reg(2, 1, 8, TRI.IntReturnReg, A);
    Call.addInput(MedVar::makeConst(0x2000, 8));
    Block.Ops.push_back(Call);
    // An unrelated implicit definition also reserves its SSA identifier.
    Original.CallClobbers.push_back({reg(10, 1, 8, TRI.IntReturnReg, A), 1});
    auto Fresh = Original;
    ASSERT_TRUE(promoteFloatCallResult(Fresh, Fresh.Blocks[0], 0, 4, A));
    const auto &Promoted = Fresh.Blocks[0].Ops[0];
    EXPECT_GT(Promoted.Output.Id, 10);
    EXPECT_EQ(Promoted.Output.RegOff, TRI.FPReturnReg);
    EXPECT_EQ(Promoted.CalleeFloatReturnBytes, 4u);
    EXPECT_FALSE(promoteFloatCallResult(Fresh, Fresh.Blocks[0], 0, 4, A));

    auto Existing = Original;
    Existing.Blocks[0].Ops[0].Output = reg(3, 1, 16, TRI.FPReturnReg, A);
    ASSERT_TRUE(promoteFloatCallResult(Existing, Existing.Blocks[0], 0, 8, A));
    EXPECT_EQ(Existing.Blocks[0].Ops[0].Output.Id, 3);
    EXPECT_EQ(Existing.Blocks[0].Ops[0].CalleeFloatReturnBytes, 8u);

    auto Unbound = Original;
    const auto Read = reg(5, 1, 16, TRI.FPReturnReg, A);
    Unbound.Blocks[0].Ops.push_back(unary(NdOp::COPY, temp(6, 1, 16, A), Read));
    EXPECT_FALSE(promoteFloatCallResult(Unbound, Unbound.Blocks[0], 0, 4, A));
    EXPECT_EQ(Unbound.Blocks[0].Ops[0].Output, Call.Output);
    EXPECT_EQ(Unbound.Blocks[0].Ops[1].Inputs[0], Read);
  }
}

TEST(MedCallingConvStackParams, SharedStackPointerPhisAreTracedOnce) {
  // Thirty diamonds each join two copies of SP, as SEH handler roots join the
  // protected range's SP with the normal path. Every value's offset is
  // computed once; a walk along every path would take 2^30 steps. The trace
  // reaches the entry SP at depth 61, within its limit.
  constexpr auto Architecture = Arch::X64;
  const auto &TRI = getTargetRegInfo(Architecture);
  const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
  MedFunc F;
  F.Blocks.resize(1);
  auto &B = F.Blocks[0];
  MedVar Current = reg(1, 0, 8, TRI.StackPointer, Architecture);
  addLiveIn(B, Current);
  int Version = 0;
  for (int Diamond = 0; Diamond < 30; ++Diamond) {
    const MedVar Left = reg(1, ++Version, 8, TRI.StackPointer, Architecture);
    const MedVar Right = reg(1, ++Version, 8, TRI.StackPointer, Architecture);
    B.Ops.push_back(unary(NdOp::COPY, Left, Current));
    B.Ops.push_back(unary(NdOp::COPY, Right, Current));
    PhiNode Join;
    Join.Output = reg(1, ++Version, 8, TRI.StackPointer, Architecture);
    Join.Args = {{0, Left}, {0, Right}};
    B.Phis.push_back(Join);
    Current = Join.Output;
  }
  const auto Address = temp(2, 0, 8, Architecture);
  B.Ops.push_back(binary(NdOp::INT_ADD, Address, Current,
                         MedVar::makeConst(Layout.EntryStackBase, 8)));
  B.Ops.push_back(unary(NdOp::LOAD, temp(3, 0, 8, Architecture), Address));
  med_calling_conv_detail::detectStackParams(F, Architecture,
                                             BinaryFormat::ELF);
  // The load is the first stack argument, after every register one.
  ASSERT_EQ(F.Params.size(), Layout.Registers.size() + 1);
  bool Read = false;
  for (const MedOp &Op : B.Ops)
    for (uint8_t I = 0; I < Op.NumInputs; ++I)
      Read |= Op.Inputs[I].Kind == MedVar::Param &&
              Op.Inputs[I].Id == int(Layout.Registers.size());
  EXPECT_TRUE(Read);
}

TEST(MedCallingConvStackParams, EscapedMIPSRecordKeepsItsPartialStackWord) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    const auto &TRI = getTargetRegInfo(A);
    const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
    const auto Width = TRI.addressRegisterBytes();
    auto Word = NdType::makeInt(Layout.SlotBytes, false);
    auto Payload = NdType::makeStruct(
        {NdType::makeArray(NdType::makeInt(1, false), 17, 17)});
    Payload->Passing = NdRecordPassing::ByValue;
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters.resize(Layout.Registers.size(), {"prefix", Word});
    Hint.Parameters.push_back({"payload", Payload});
    Hint.Parameters.push_back({"tail", Word});
    ASSERT_TRUE(mips::assignRecordSourceABI(Hint, A, BinaryFormat::ELF));
    const auto &Pieces = Hint.Parameters[Layout.Registers.size()].Components;
    ASSERT_EQ(Pieces.size(), (17u + Layout.SlotBytes - 1) / Layout.SlotBytes);
    ASSERT_EQ(Pieces.back().ValueBytes, 1u);
    for (bool Escape : {false, true}) {
      SCOPED_TRACE(::testing::Message() << unsigned(A) << '/' << Escape);
      MedFunc F;
      auto &B = F.Blocks.emplace_back();
      const auto SP = reg(1, 0, Width, TRI.StackPointer, A);
      addLiveIn(B, SP);
      const auto Address = [&](int Id, int64_t Offset) {
        auto Address = temp(Id, 0, Width, A);
        B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                               MedVar::makeConst(Offset, Width)));
        return Address;
      };
      if (Escape) {
        const auto First = Address(2, Pieces.front().EntryStackOffset);
        B.Ops.push_back(binary(NdOp::STORE, {},
                               reg(3, 0, Width, Layout.Registers.front(), A),
                               First));
      }
      const auto Last = Address(4, Pieces.back().EntryStackOffset);
      B.Ops.push_back(unary(NdOp::LOAD, temp(5, 0, 1, A), Last));
      const auto Tail =
          Address(6, Hint.Parameters.back().Location.EntryStackOffset);
      B.Ops.push_back(unary(NdOp::LOAD, temp(7, 0, Layout.SlotBytes, A), Tail));
      med_calling_conv_detail::detectStackParams(F, A, BinaryFormat::ELF, 0,
                                                 nullptr, &Hint);
      std::vector<std::pair<int, int64_t>> Expected;
      if (Escape)
        for (const auto &Piece : Pieces)
          Expected.emplace_back(Layout.Registers.size() + Expected.size(),
                                Piece.EntryStackOffset);
      EXPECT_EQ(F.MutableStackParamHomes, Expected);
      const auto &LastRead = B.Ops[B.Ops.size() - 3];
      EXPECT_EQ(LastRead.Opcode == NdOp::LOAD, Escape);
      EXPECT_EQ(B.Ops.back().Opcode, NdOp::COPY);
    }
  }
}

TEST(MedCallingConvStackParams, MutableHomesFollowEveryRegisterParameter) {
  for (const auto Architecture :
       {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64, Arch::MIPS32,
        Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL, Arch::MIPS64N32,
        Arch::MIPS64N32EL}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
    const auto FPRegisters = TRI.floatingParamRegs(BinaryFormat::ELF);
    const bool StackFollowsUsedRegisters = Architecture == Arch::X86;
    const int64_t StackBase =
        StackFollowsUsedRegisters ? 4 : Layout.EntryStackBase;
    // MIPS N32 and N64 give an argument one slot, which its register in
    // either file holds.
    const bool SharedSlots =
        Architecture == Arch::MIPS64 || Architecture == Arch::MIPS64EL ||
        Architecture == Arch::MIPS64N32 || Architecture == Arch::MIPS64N32EL;
    for (const unsigned FPCount : {0u, 1u, unsigned(FPRegisters.size())})
      for (const bool PartialIntegerPrefix : {false, true}) {
        // cdecl/fastcall pass floating arguments on the stack.
        if ((StackFollowsUsedRegisters && FPCount) ||
            FPCount > FPRegisters.size() ||
            (PartialIntegerPrefix && Layout.Registers.empty()))
          continue;
        const auto AddressBytes = TRI.addressRegisterBytes();
        SCOPED_TRACE(testing::Message() << int(Architecture) << ':' << FPCount
                                        << ':' << PartialIntegerPrefix);
        MedFunc F;
        F.Blocks.resize(1);
        auto &B = F.Blocks[0];
        const auto SP = reg(1, 0, AddressBytes, TRI.StackPointer, Architecture);
        addLiveIn(B, SP);
        if (PartialIntegerPrefix) {
          auto P = reg(100, 0, TRI.FullRegWidth, Layout.Registers.front(),
                       Architecture);
          P.Kind = MedVar::Param;
          F.Params.push_back(P);
        }
        const unsigned FirstFP = SharedSlots && PartialIntegerPrefix ? 1 : 0;
        const unsigned EndFP =
            std::min(FirstFP + FPCount, unsigned(FPRegisters.size()));
        for (unsigned I = FirstFP; I < EndFP; ++I) {
          auto P = reg(200 + I, 0, 8, FPRegisters[I], Architecture);
          P.Kind = MedVar::Param;
          F.Params.push_back(P);
        }
        const auto Address = temp(2, 0, AddressBytes, Architecture);
        const auto Value = temp(3, 0, 4, Architecture);
        B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                               MedVar::makeConst(StackBase, AddressBytes)));
        B.Ops.push_back(unary(NdOp::LOAD, Value, Address));
        B.Ops.push_back(binary(NdOp::STORE, {}, Address, Value));
        if (StackFollowsUsedRegisters)
          detectCdeclStackParams(F, Architecture, BinaryFormat::ELF);
        else
          med_calling_conv_detail::detectStackParams(F, Architecture,
                                                     BinaryFormat::ELF);
        const int RegisterSlots = StackFollowsUsedRegisters
                                      ? int(PartialIntegerPrefix)
                                      : int(Layout.Registers.size());
        const int StackPosition =
            RegisterSlots + (SharedSlots ? 0 : int(FPCount));
        ASSERT_EQ(F.Params.size(), unsigned(StackPosition + 1));
        for (unsigned I = 0; SharedSlots && I < Layout.Registers.size(); ++I)
          EXPECT_EQ(F.Params[I].RegOff, I >= FirstFP && I < EndFP
                                            ? FPRegisters[I]
                                            : Layout.Registers[I]);
        ASSERT_EQ(F.MutableStackParamHomes.size(), 1u);
        EXPECT_EQ(F.MutableStackParamHomes[0].first, StackPosition);
        EXPECT_EQ(F.MutableStackParamHomes[0].second, StackBase);
        EXPECT_EQ(F.Params.back().RegOff, kNoParamReg);
        // The ABI slot identity excludes FP registers; the vector position
        // used to seed its physical home includes them.
        EXPECT_EQ(F.Params.back().Id, RegisterSlots);
        EXPECT_EQ(B.Ops[B.Ops.size() - 2].Opcode, NdOp::LOAD);
      }
  }
}

TEST(MedCallingConvStackParams, ASlotIsHeldByOneRegisterOfEitherFile) {
  // Floating arguments in the second and the last slot, found before the
  // integer ones, and a stack argument after them: the slots between them are
  // the only ones an integer register can hold.
  for (const auto &[Architecture, Format] :
       {std::pair{Arch::X64, BinaryFormat::COFF},
        std::pair{Arch::MIPS64EL, BinaryFormat::ELF}}) {
    SCOPED_TRACE(int(Architecture));
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Layout = TRI.integerArgumentLayout(Format);
    const auto FPRegisters = TRI.floatingParamRegs(Format);
    const unsigned Slots = Layout.Registers.size(), Last = Slots - 1;
    ASSERT_GE(FPRegisters.size(), Slots);
    const auto AddressBytes = TRI.addressRegisterBytes();
    MedFunc F;
    F.Blocks.resize(1);
    auto &B = F.Blocks[0];
    const auto SP = reg(1, 0, AddressBytes, TRI.StackPointer, Architecture);
    addLiveIn(B, SP);
    for (const unsigned I : {1u, Last}) {
      auto P = reg(200 + I, 0, 8, FPRegisters[I], Architecture);
      P.Kind = MedVar::Param;
      F.Params.push_back(P);
    }
    const auto Address = temp(2, 0, AddressBytes, Architecture);
    B.Ops.push_back(
        binary(NdOp::INT_ADD, Address, SP,
               MedVar::makeConst(Layout.EntryStackBase, AddressBytes)));
    B.Ops.push_back(unary(NdOp::LOAD, temp(3, 0, 8, Architecture), Address));
    med_calling_conv_detail::detectStackParams(F, Architecture, Format);
    ASSERT_EQ(F.Params.size(), Slots + 1);
    for (unsigned I = 0; I < Slots; ++I)
      EXPECT_EQ(F.Params[I].RegOff,
                I == 1 || I == Last ? FPRegisters[I] : Layout.Registers[I]);
    EXPECT_EQ(F.Params.back().RegOff, kNoParamReg);
    EXPECT_EQ(F.Params.back().Id, int(Slots));
  }
}

TEST(MedCallingConvFPStack, InstructionOwnedReadsRecoverTheIncomingBytes) {
  for (auto Architecture : {Arch::X86, Arch::X64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (auto Id :
           {Intrinsic::X86FPArithMemoryState, Intrinsic::X86FPRoundMemoryState,
            Intrinsic::X86FPApprox12MemoryState,
            Intrinsic::X86FPFmaMemoryState})
        for (unsigned Bytes : {4u, 8u}) {
          if (Id == Intrinsic::X86FPApprox12MemoryState && Bytes == 8)
            continue;
          SCOPED_TRACE(testing::Message()
                       << int(Architecture) << ':' << int(Format) << ':'
                       << int(Id) << ':' << Bytes);
          const auto &TRI = getTargetRegInfo(Architecture);
          const auto Layout = TRI.integerArgumentLayout(Format);
          const int64_t Base =
              Architecture == Arch::X86 ? 4 : Layout.EntryStackBase;
          MedFunc F;
          F.Blocks.resize(1);
          auto &B = F.Blocks[0];
          const auto SP =
              reg(1, 0, TRI.PointerSize, TRI.StackPointer, Architecture);
          addLiveIn(B, SP);
          const auto Address = temp(2, 0, 8, Architecture);
          B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                                 MedVar::makeConst(Base, TRI.PointerSize)));
          MedOp Read;
          Read.Opcode = NdOp::INTRINSIC;
          Read.Output = temp(
              3, 0,
              Id == Intrinsic::X86FPApprox12MemoryState ? Bytes : Bytes + 4,
              Architecture);
          Read.addInput(MedVar::makeConst(unsigned(Id), 2));
          Read.addInput(Address);
          const bool Fma = Id == Intrinsic::X86FPFmaMemoryState;
          const unsigned Control =
              Fma ? makeX86FPFmaStateControl(1, Bytes == 8, true, true, false,
                                             false)
              : Id == Intrinsic::X86FPArithMemoryState
                  ? 16 | (Bytes == 8 ? 8 : 0)
              : Id == Intrinsic::X86FPRoundMemoryState
                  ? 4 | (Bytes == 8 ? 2 : 0)
                  : 2;
          Read.addInput(MedVar::makeConst(Control, Fma ? 2 : 1));
          if (Fma) {
            Read.addInput(MedVar::makeConst(0, Bytes));
            Read.addInput(MedVar::makeConst(0, Bytes));
          } else if (Id == Intrinsic::X86FPArithMemoryState)
            Read.addInput(MedVar::makeConst(0, Bytes));
          else if (Id == Intrinsic::X86FPRoundMemoryState)
            Read.addInput(MedVar::makeConst(4, 1));
          if (Id != Intrinsic::X86FPApprox12MemoryState)
            Read.addInput(MedVar::makeConst(0x1f80, 4));
          ASSERT_TRUE(x86FPStateShapeIsValid(
              Id, x86FPStateMedShape(Read, Architecture)));
          B.Ops.push_back(Read);
          if (Architecture == Arch::X86)
            detectCdeclStackParams(F, Architecture, Format);
          else
            med_calling_conv_detail::detectStackParams(F, Architecture, Format);
          ASSERT_FALSE(F.Params.empty());
          EXPECT_TRUE(F.MutableStackParamHomes.empty());
          const auto &ValueRead = F.Blocks[0].Ops.back();
          const auto Expected = Fma ? Intrinsic::X86FPFmaState
                                : Id == Intrinsic::X86FPArithMemoryState
                                    ? Intrinsic::X86FPArithState
                                : Id == Intrinsic::X86FPRoundMemoryState
                                    ? Intrinsic::X86FPRoundState
                                    : Intrinsic::X86FPApprox12State;
          EXPECT_EQ(ValueRead.Inputs[0].ConstVal, unsigned(Expected));
          EXPECT_TRUE(x86FPStateShapeIsValid(
              Expected, x86FPStateMedShape(ValueRead, Architecture)));
          EXPECT_EQ(ValueRead.Output, Read.Output);
          if (Id != Intrinsic::X86FPApprox12MemoryState)
            EXPECT_EQ(ValueRead.Inputs[Fma ? 5 : 4], Read.Inputs[Fma ? 5 : 4]);
          const auto &Source =
              ValueRead.Inputs[Fma                                      ? 4
                               : Id == Intrinsic::X86FPArithMemoryState ? 3
                                                                        : 2];
          EXPECT_EQ(Source.Size, Bytes);
          if (Architecture == Arch::X86 && Bytes == 8) {
            ASSERT_EQ(F.Blocks[0].Ops.size(), 4u);
            const auto &Compose = F.Blocks[0].Ops[2];
            EXPECT_EQ(Compose.Opcode, NdOp::CONCAT);
            EXPECT_EQ(Compose.Output, Source);
            EXPECT_EQ(Compose.Inputs[0].Id, 1);
            EXPECT_EQ(Compose.Inputs[1].Id, 0);
          } else {
            EXPECT_EQ(Source.Kind, MedVar::Param);
            EXPECT_EQ(Source.Id, Architecture == Arch::X86
                                     ? 0
                                     : int(Layout.Registers.size()));
          }
        }
}

TEST(MedCallingConvFPStack,
     ScalarConversionUsesSourceExtentAndPreservesControl) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
    for (unsigned Control = 0; Control < 16; ++Control) {
      if (!x86FPScalarConvertControlIsValid(Control))
        continue;
      SCOPED_TRACE(testing::Message() << int(Format) << ':' << Control);
      constexpr auto Architecture = Arch::X64;
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto Layout = TRI.integerArgumentLayout(Format);
      MedFunc F;
      F.Blocks.resize(1);
      auto &B = F.Blocks[0];
      const auto SP = reg(1, 0, 8, TRI.StackPointer, Architecture);
      addLiveIn(B, SP);
      const auto Address = temp(2, 0, 8, Architecture);
      B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                             MedVar::makeConst(Layout.EntryStackBase, 8)));
      MedOp Read;
      Read.Opcode = NdOp::INTRINSIC;
      Read.Output = temp(3, 0, x86FPScalarConvertDestinationBytes(Control) + 4,
                         Architecture);
      Read.addInput(MedVar::makeConst(
          unsigned(Intrinsic::X86FPScalarConvertMemoryState), 2));
      Read.addInput(Address);
      Read.addInput(MedVar::makeConst(Control, 1));
      Read.addInput(MedVar::makeConst(0x9fa5, 4));
      B.Ops.push_back(Read);
      med_calling_conv_detail::detectStackParams(F, Architecture, Format);
      ASSERT_FALSE(F.Params.empty());
      EXPECT_TRUE(F.MutableStackParamHomes.empty());
      const auto &ValueRead = F.Blocks[0].Ops.back();
      EXPECT_EQ(ValueRead.Inputs[0].ConstVal,
                unsigned(Intrinsic::X86FPScalarConvertState));
      EXPECT_TRUE(
          x86FPStateShapeIsValid(Intrinsic::X86FPScalarConvertState,
                                 x86FPStateMedShape(ValueRead, Architecture)));
      EXPECT_EQ(ValueRead.Output, Read.Output);
      EXPECT_EQ(ValueRead.Inputs[2], Read.Inputs[2]);
      EXPECT_EQ(ValueRead.Inputs[3], Read.Inputs[3]);
      EXPECT_EQ(ValueRead.Inputs[1].Size,
                x86FPScalarConvertSourceBytes(Control));
      EXPECT_EQ(ValueRead.Inputs[1].Kind, MedVar::Param);
      EXPECT_EQ(ValueRead.Inputs[1].Id, int(Layout.Registers.size()));
    }
}

TEST(MedCallingConvFPStack,
     PackedConversionRetainsEverySourceHomeAndMemoryContract) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
    for (unsigned Control = 0; Control < 32; ++Control) {
      if (!x86FPPackedConvertControlIsValid(Control))
        continue;
      SCOPED_TRACE(testing::Message() << int(Format) << ':' << Control);
      const auto &TRI = getTargetRegInfo(Arch::X64);
      const auto Layout = TRI.integerArgumentLayout(Format);
      MedFunc F;
      F.Blocks.resize(1);
      auto &B = F.Blocks[0];
      const auto SP = reg(1, 0, 8, TRI.StackPointer, Arch::X64);
      addLiveIn(B, SP);
      const auto Address = temp(2, 0, 8, Arch::X64);
      B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                             MedVar::makeConst(Layout.EntryStackBase, 8)));
      MedOp Read;
      Read.Opcode = NdOp::INTRINSIC;
      Read.Output = temp(3, 0, x86FPPackedConvertDestinationBytes(Control) + 4,
                         Arch::X64);
      Read.addInput(MedVar::makeConst(
          unsigned(Intrinsic::X86FPPackedConvertMemoryState), 2));
      Read.addInput(Address);
      Read.addInput(MedVar::makeConst(Control, 1));
      Read.addInput(MedVar::makeConst(0x1f80, 4));
      B.Ops.push_back(Read);
      med_calling_conv_detail::detectStackParams(F, Arch::X64, Format);
      EXPECT_EQ(F.Blocks[0].Ops.back().Inputs[0].ConstVal,
                Read.Inputs[0].ConstVal);
      const unsigned Slots = x86FPPackedConvertSourceBytes(Control) / 8;
      ASSERT_EQ(F.MutableStackParamHomes.size(), Slots);
      for (unsigned Slot = 0; Slot < Slots; ++Slot) {
        EXPECT_EQ(F.MutableStackParamHomes[Slot].first,
                  int(Layout.Registers.size() + Slot));
        EXPECT_EQ(F.MutableStackParamHomes[Slot].second,
                  Layout.EntryStackBase + int64_t(Slot * 8));
      }
    }
}

TEST(MedCallingConvFPStack, F16CReadsRetainSourceHomesAndStoresAreNotReads) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
    for (unsigned Control = 0; Control < 4; ++Control) {
      if (Control & 1)
        continue;
      SCOPED_TRACE(testing::Message() << int(Format) << ':' << Control);
      const auto &TRI = getTargetRegInfo(Arch::X64);
      const auto Layout = TRI.integerArgumentLayout(Format);
      MedFunc F;
      F.Blocks.resize(1);
      auto &B = F.Blocks[0];
      const auto SP = reg(1, 0, 8, TRI.StackPointer, Arch::X64);
      addLiveIn(B, SP);
      const auto Address = temp(2, 0, 8, Arch::X64);
      B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                             MedVar::makeConst(Layout.EntryStackBase, 8)));
      MedOp Read;
      Read.Opcode = NdOp::INTRINSIC;
      Read.Output = temp(3, 0, x86F16CDestinationBytes(Control) + 4, Arch::X64);
      Read.addInput(
          MedVar::makeConst(unsigned(Intrinsic::X86F16CReadState), 2));
      Read.addInput(Address);
      Read.addInput(MedVar::makeConst(Control, 1));
      Read.addInput(MedVar::makeConst(0, 1));
      Read.addInput(MedVar::makeConst(0x1f80, 4));
      const auto Descriptor = med_calling_conv_detail::stackMemoryRead(Read);
      ASSERT_TRUE(Descriptor);
      EXPECT_EQ(Descriptor->Bytes, x86F16CSourceBytes(Control));
      EXPECT_FALSE(Descriptor->ScalarFP);
      MedOp Store;
      Store.Opcode = NdOp::INTRINSIC;
      Store.Output = temp(9, 0, 4, Arch::X64);
      Store.addInput(
          MedVar::makeConst(unsigned(Intrinsic::X86F16CStoreState), 2));
      Store.addInput(Address);
      Store.addInput(MedVar::makeConst(0, x86F16CSourceBytes(Control | 1)));
      Store.addInput(MedVar::makeConst(Control | 1, 1));
      Store.addInput(MedVar::makeConst(0, 1));
      Store.addInput(MedVar::makeConst(0x1f80, 4));
      EXPECT_TRUE(x86FPStateShapeIsValid(Intrinsic::X86F16CStoreState,
                                         x86FPStateMedShape(Store)));
      EXPECT_FALSE(med_calling_conv_detail::stackMemoryRead(Store));
      B.Ops.push_back(Read);
      med_calling_conv_detail::detectStackParams(F, Arch::X64, Format);
      EXPECT_EQ(F.Blocks[0].Ops.back().Inputs[0].ConstVal,
                Read.Inputs[0].ConstVal);
      const unsigned Slots = x86F16CSourceBytes(Control) / 8;
      ASSERT_EQ(F.MutableStackParamHomes.size(), Slots);
      for (unsigned Slot = 0; Slot < Slots; ++Slot) {
        EXPECT_EQ(F.MutableStackParamHomes[Slot].first,
                  int(Layout.Registers.size() + Slot));
        EXPECT_EQ(F.MutableStackParamHomes[Slot].second,
                  Layout.EntryStackBase + int64_t(Slot * 8));
      }
    }
}

TEST(MedCallingConvFPStack, ScalarFlagComparisonRetainsBothValuesAndMxcsr) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
    for (unsigned Control = 0; Control < 8; ++Control) {
      const auto &TRI = getTargetRegInfo(Arch::X64);
      const auto Layout = TRI.integerArgumentLayout(Format);
      MedFunc F;
      F.Blocks.resize(1);
      auto &B = F.Blocks[0];
      const auto SP = reg(1, 0, 8, TRI.StackPointer, Arch::X64);
      addLiveIn(B, SP);
      const auto Address = temp(2, 0, 8, Arch::X64);
      B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                             MedVar::makeConst(Layout.EntryStackBase, 8)));
      MedOp Read;
      Read.Opcode = NdOp::INTRINSIC;
      Read.Output = temp(3, 0, 8, Arch::X64);
      Read.addInput(
          MedVar::makeConst(unsigned(Intrinsic::X86FPComiMemoryState), 2));
      Read.addInput(Address);
      Read.addInput(MedVar::makeConst(Control, 1));
      const auto Left = MedVar::makeConst(0, x86FPComiElementBytes(Control));
      const auto State = MedVar::makeConst(0x1fa5, 4);
      Read.addInput(Left);
      Read.addInput(State);
      const auto Descriptor = med_calling_conv_detail::stackMemoryRead(Read);
      ASSERT_TRUE(Descriptor);
      EXPECT_TRUE(Descriptor->ScalarFP);
      EXPECT_EQ(Descriptor->Bytes, x86FPComiElementBytes(Control));
      B.Ops.push_back(Read);
      med_calling_conv_detail::detectStackParams(F, Arch::X64, Format);
      const auto &Value = F.Blocks[0].Ops.back();
      EXPECT_EQ(Value.Inputs[0].ConstVal, unsigned(Intrinsic::X86FPComiState));
      EXPECT_EQ(Value.Inputs[1].ConstVal, Control);
      EXPECT_EQ(Value.Inputs[2], Left);
      EXPECT_EQ(Value.Inputs[3].Size, x86FPComiElementBytes(Control));
      EXPECT_EQ(Value.Inputs[4], State);
      EXPECT_TRUE(x86FPStateShapeIsValid(Intrinsic::X86FPComiState,
                                         x86FPStateMedShape(Value, Arch::X64)));
      EXPECT_TRUE(F.MutableStackParamHomes.empty());
    }
}

TEST(MedCallingConvFPStack,
     ScalarMaskComparisonRetainsPredicateBothValuesAndMxcsr) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
    for (unsigned Control : {2U, 3U, 6U, 7U})
      for (unsigned Immediate : {8U, 16U, 0xe8U, 255U}) {
        const auto &TRI = getTargetRegInfo(Arch::X64);
        const auto Layout = TRI.integerArgumentLayout(Format);
        MedFunc F;
        F.Blocks.resize(1);
        auto &B = F.Blocks[0];
        const auto SP = reg(1, 0, 8, TRI.StackPointer, Arch::X64);
        addLiveIn(B, SP);
        const auto Address = temp(2, 0, 8, Arch::X64);
        B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                               MedVar::makeConst(Layout.EntryStackBase, 8)));
        const unsigned Bytes = x86FPMaskCompareElementBytes(Control);
        MedOp Read;
        Read.Opcode = NdOp::INTRINSIC;
        Read.Output = temp(3, 0, Bytes + 4, Arch::X64);
        Read.addInput(MedVar::makeConst(
            unsigned(Intrinsic::X86FPMaskCompareMemoryState), 2));
        Read.addInput(Address);
        Read.addInput(MedVar::makeConst(Control, 1));
        Read.addInput(MedVar::makeConst(Immediate, 1));
        const auto Left = MedVar::makeConst(0, Bytes),
                   State = MedVar::makeConst(0x1fa5, 4);
        Read.addInput(Left);
        Read.addInput(State);
        const auto Descriptor = med_calling_conv_detail::stackMemoryRead(Read);
        ASSERT_TRUE(Descriptor);
        EXPECT_TRUE(Descriptor->ScalarFP);
        EXPECT_EQ(Descriptor->Bytes, Bytes);
        B.Ops.push_back(Read);
        med_calling_conv_detail::detectStackParams(F, Arch::X64, Format);
        const auto &Value = F.Blocks[0].Ops.back();
        EXPECT_EQ(Value.Inputs[0].ConstVal,
                  unsigned(Intrinsic::X86FPMaskCompareState));
        EXPECT_EQ(Value.Inputs[1].ConstVal, Control);
        EXPECT_EQ(Value.Inputs[2].ConstVal, Immediate);
        EXPECT_EQ(Value.Inputs[3], Left);
        EXPECT_EQ(Value.Inputs[4].Size, Bytes);
        EXPECT_EQ(Value.Inputs[5], State);
        EXPECT_TRUE(
            x86FPStateShapeIsValid(Intrinsic::X86FPMaskCompareState,
                                   x86FPStateMedShape(Value, Arch::X64)));
        EXPECT_TRUE(F.MutableStackParamHomes.empty());
      }
}

TEST(MedCallingConvFPStack, MemoryOwnershipAndMalformedReadsAreConservative) {
  for (auto Architecture : {Arch::X86, Arch::X64})
    for (unsigned Mode = 0; Mode < 8; ++Mode) {
      SCOPED_TRACE(testing::Message() << int(Architecture) << ':' << Mode);
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto Layout = TRI.integerArgumentLayout(BinaryFormat::COFF);
      const int64_t Base = Architecture == Arch::X86 ? 4 : 40;
      const unsigned Slot = TRI.PointerSize;
      MedFunc F;
      F.Blocks.resize(1);
      auto &B = F.Blocks[0];
      const auto SP = reg(1, 0, Slot, TRI.StackPointer, Architecture);
      addLiveIn(B, SP);
      const auto Address = temp(2, 0, 8, Architecture);
      const unsigned Bytes = Mode == 3 ? 16 : 8;
      const int64_t Offset = Mode == 4   ? Base + 1
                             : Mode == 7 ? Base - Slot
                                         : Base;
      B.Ops.push_back(
          binary(NdOp::INT_ADD, Address, SP, MedVar::makeConst(Offset, Slot)));
      MedOp Read;
      Read.Opcode = NdOp::INTRINSIC;
      Read.Output = temp(3, 0, Bytes + 4, Architecture);
      Read.addInput(
          MedVar::makeConst(unsigned(Intrinsic::X86FPArithMemoryState), 2));
      Read.addInput(Address);
      Read.addInput(MedVar::makeConst(Mode == 3 ? 8 : 24, 1));
      Read.addInput(MedVar::makeConst(0, Bytes));
      Read.addInput(MedVar::makeConst(0x1f80, 4));
      if (Mode == 0) {
        const auto HighAddress = temp(4, 0, 8, Architecture);
        B.Ops.push_back(binary(NdOp::INT_ADD, HighAddress, Address,
                               MedVar::makeConst(Slot, 8)));
        MedOp Store;
        Store.Opcode = NdOp::STORE;
        Store.addInput(HighAddress);
        Store.addInput(MedVar::makeConst(1, Slot));
        B.Ops.push_back(Store);
      } else if (Mode == 1) {
        MedOp Call;
        Call.Opcode = NdOp::CALL;
        Call.addInput(MedVar::makeConst(0x2000, 8));
        Call.addInput(Address);
        B.Ops.push_back(Call);
      } else if (Mode == 2)
        Read.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
      else if (Mode == 5)
        Read.Inputs[2].ConstVal = 20; // FMA has no contract in this family.
      else if (Mode == 6)
        Read.Inputs[0].ConstVal |= UINT64_C(1) << 32;
      B.Ops.push_back(Read);
      if (Architecture == Arch::X86)
        detectCdeclStackParams(F, Architecture, BinaryFormat::COFF);
      else
        med_calling_conv_detail::detectStackParams(F, Architecture,
                                                   BinaryFormat::COFF);
      const bool AdjacentWrite = Mode == 0 && Architecture == Arch::X64;
      EXPECT_EQ(F.Blocks[0].Ops.back().Inputs[0].ConstVal,
                AdjacentWrite ? unsigned(Intrinsic::X86FPArithState)
                              : Read.Inputs[0].ConstVal);
      if (Mode == 2 || Mode >= 5) {
        EXPECT_TRUE(F.Params.empty());
        EXPECT_TRUE(F.MutableStackParamHomes.empty());
      } else {
        ASSERT_FALSE(F.Params.empty());
        if (AdjacentWrite) {
          EXPECT_TRUE(F.MutableStackParamHomes.empty());
          continue;
        }
        const unsigned Slots = (Offset - Base + Bytes + Slot - 1) / Slot;
        ASSERT_EQ(F.MutableStackParamHomes.size(), Slots);
        const int First =
            Architecture == Arch::X86 ? 0 : int(Layout.Registers.size());
        for (unsigned I = 0; I < Slots; ++I) {
          EXPECT_EQ(F.MutableStackParamHomes[I].first, First + int(I));
          EXPECT_EQ(F.MutableStackParamHomes[I].second,
                    Base + int64_t(I * Slot));
        }
      }
    }
}

TEST(MedCallingConvFPStack, ExtendedLoadReadsEverySlotItReaches) {
  // `fld tbyte` of a long double argument ends two bytes into its last slot:
  // the third i386 one, the second of the 16 bytes x86-64 passes it in.
  for (auto Architecture : {Arch::X86, Arch::X64})
    for (auto Format : {BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool WritesLastSlot : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << int(Architecture) << ':' << int(Format) << ':'
                     << WritesLastSlot);
        const auto &TRI = getTargetRegInfo(Architecture);
        const auto Layout = TRI.integerArgumentLayout(Format);
        const bool I386 = Architecture == Arch::X86;
        const int64_t Base = I386 ? 4 : Layout.EntryStackBase;
        const unsigned Slot = TRI.PointerSize;
        const unsigned Slots = I386 ? 3 : 2;
        MedFunc F;
        F.Blocks.resize(1);
        auto &B = F.Blocks[0];
        const auto SP = reg(1, 0, Slot, TRI.StackPointer, Architecture);
        addLiveIn(B, SP);
        const auto Address = temp(2, 0, Slot, Architecture);
        B.Ops.push_back(
            binary(NdOp::INT_ADD, Address, SP, MedVar::makeConst(Base, Slot)));
        if (WritesLastSlot) {
          const auto LastAddress = temp(4, 0, Slot, Architecture);
          B.Ops.push_back(
              binary(NdOp::INT_ADD, LastAddress, SP,
                     MedVar::makeConst(Base + (Slots - 1) * Slot, Slot)));
          MedOp Store;
          Store.Opcode = NdOp::STORE;
          Store.addInput(LastAddress);
          Store.addInput(MedVar::makeConst(0, Slot));
          B.Ops.push_back(Store);
        }
        const auto Load =
            unary(NdOp::LOAD, temp(3, 0, 10, Architecture), Address);
        B.Ops.push_back(Load);
        if (I386)
          detectCdeclStackParams(F, Architecture, Format);
        else
          med_calling_conv_detail::detectStackParams(F, Architecture, Format);
        const int First = I386 ? 0 : int(Layout.Registers.size());
        ASSERT_EQ(F.Params.size(), size_t(First) + Slots);
        if (WritesLastSlot) {
          // The written slot's home is memory, and so is the whole read.
          EXPECT_EQ(B.Ops.back().Opcode, NdOp::LOAD);
          continue;
        }
        EXPECT_TRUE(F.MutableStackParamHomes.empty());
        int Above = 4;
        for (const auto &Parameter : F.Params)
          Above = std::max(Above, Parameter.Id + 1);
        const auto &Value = B.Ops.back();
        EXPECT_EQ(Value.Opcode, NdOp::CONCAT);
        EXPECT_EQ(Value.Output, Load.Output);
        ASSERT_EQ(Value.NumInputs, 2);
        // The sign and exponent are the last slot's low two bytes.
        const auto &High = B.Ops[B.Ops.size() - 2];
        EXPECT_EQ(High.Opcode, NdOp::SUBBYTES);
        EXPECT_EQ(High.Output, Value.Inputs[0]);
        EXPECT_EQ(High.Output.Size, 2);
        EXPECT_GE(High.Output.Id, Above);
        EXPECT_EQ(High.Inputs[0].Kind, MedVar::Param);
        EXPECT_EQ(High.Inputs[0].Id, First + int(Slots) - 1);
        EXPECT_EQ(High.Inputs[0].Size, Slot);
        EXPECT_EQ(High.Inputs[1].ConstVal, 0u);
        // The significand is the slots below it.
        const auto &Low = Value.Inputs[1];
        EXPECT_EQ(Low.Size, 8);
        if (I386) {
          const auto &Compose = B.Ops[B.Ops.size() - 3];
          EXPECT_EQ(Compose.Opcode, NdOp::CONCAT);
          EXPECT_EQ(Compose.Output, Low);
          EXPECT_GE(Compose.Output.Id, Above);
          EXPECT_EQ(Compose.Inputs[0].Id, 1);
          EXPECT_EQ(Compose.Inputs[1].Id, 0);
        } else {
          EXPECT_EQ(Low.Kind, MedVar::Param);
          EXPECT_EQ(Low.Id, First);
        }
      }
}

TEST(MedCallingConvValueFlow, FPInputsFollowOnlyAuthenticatedCallPrefixes) {
  constexpr auto A = Arch::AArch64;
  const auto &TRI = getTargetRegInfo(A);
  for (unsigned Mutation = 0; Mutation != 22; ++Mutation) {
    SCOPED_TRACE(Mutation);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    auto &B = F.Blocks[0];
    B.Id = 0;
    B.StartAddr = F.Entry;
    const auto Incoming = reg(10, 0, 16, TRI.FPParamRegs[1], A);
    addLiveIn(B, Incoming);
    const auto SavedOffset = TRI.VecRegBase + 13 * TRI.VecRegStride;
    const auto Saved = reg(20, 0, 16, SavedOffset, A);
    B.Ops.push_back(unary(NdOp::COPY, Saved, Incoming));
    for (unsigned I = 1; I <= 2; ++I) {
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = 0x1004 + I * 4;
      Call.CallSiteId = I;
      Call.addInput(MedVar::makeConst(0x2000 + I * 4, 8));
      B.Ops.push_back(Call);
      auto Before = Saved;
      Before.SSAVer = I - 1;
      auto After = Saved;
      After.SSAVer = I;
      F.CallClobbers.push_back({After, I, Before, 8});
    }
    auto Final = Saved;
    Final.SSAVer = 2;
    const auto Narrow = temp(30, 0, Mutation == 1 || Mutation == 2 ? 4 : 8, A);
    B.Ops.push_back(binary(NdOp::SUBBYTES, Narrow, Final,
                           MedVar::makeConst(Mutation == 2   ? 4
                                             : Mutation == 3 ? 8
                                                             : 0,
                                             4)));
    if (Mutation != 15)
      B.Ops.push_back(
          binary(Mutation == 14 ? NdOp::INT_XOR : NdOp::INT_ADD,
                 temp(31, 0, Narrow.Size, A), Narrow,
                 Mutation == 14 ? Narrow : MedVar::makeConst(1, Narrow.Size)));
    auto &C = F.CallClobbers[0];
    if (Mutation == 4)
      C.PreservedPrefixSize = 0;
    if (Mutation == 5)
      C.PreservedPrefixSize = 4;
    if (Mutation == 6)
      C.PreservedInput.RegOff += TRI.VecRegStride;
    if (Mutation == 7)
      ++C.PreservedInput.Id;
    if (Mutation == 8)
      C.PreservedInput.SSAVer = C.Value.SSAVer;
    if (Mutation == 9)
      C.Value.Size = 8;
    if (Mutation == 10)
      C.CallSiteId = 3;
    if (Mutation == 11)
      B.Ops[3].CallSiteId = 1;
    if (Mutation == 12)
      B.Ops[2].DoesNotReturn = true;
    if (Mutation == 13)
      B.Ops[2].PreservesCallerSaved = true;
    if (Mutation == 16)
      F.CallClobbers[1].PreservedPrefixSize = 0;
    if (Mutation == 17)
      F.CallClobbers[1].PreservedPrefixSize = 12;
    if (Mutation == 18)
      C.PreservedInput.Kind = MedVar::Temp;
    if (Mutation == 19)
      C.Value.Kind = MedVar::Temp;
    if (Mutation == 20)
      C.PreservedInput.Size = 8;
    if (Mutation == 21)
      C.PreservedPrefixSize = 64;
    const std::map<std::pair<uint64_t, uint16_t>, int> Vars{
        {{Incoming.RegOff, Incoming.Size}, Incoming.Id},
        {{Saved.RegOff, Saved.Size}, Saved.Id}};
    detectFPParams(F, B, TRI, Vars, A, BinaryFormat::MachO);
    EXPECT_EQ(F.Params.size(), Mutation <= 2 ? 1U : 0U);
    if (!F.Params.empty()) {
      EXPECT_EQ(F.Params[0].RegOff, Incoming.RegOff);
      EXPECT_EQ(F.Params[0].Id, Incoming.Id);
    }
  }
}

MedFunc recoverDirectCallWithArgumentPhis(Arch TheArch, int ArgIdx,
                                          std::vector<MedVar> EntryValues,
                                          std::vector<PhiNode> Phis) {
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "argument_phi_caller";
  Func.Blocks.resize(2);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1};
  for (const MedVar &Value : EntryValues)
    addLiveIn(Func.Blocks[0], Value);

  MedBlock &CallBlock = Func.Blocks[1];
  CallBlock.Id = 1;
  CallBlock.Preds = {0, 1};
  CallBlock.Succs = {1};
  CallBlock.Phis = std::move(Phis);
  for (int K = 0; K < ArgIdx; ++K)
    CallBlock.Ops.push_back(
        unary(NdOp::COPY,
              reg(100 + K, 0, TRI.PointerSize, TRI.IntParamRegs[K], TheArch),
              MedVar::makeConst(K + 1, TRI.PointerSize)));

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = reg(300, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  CallBlock.Ops.push_back(Call);

  const int Arity = ArgIdx + 1;
  const std::map<va_t, std::string> Names{{Callee, "callee"}};
  std::map<va_t, int> RegArity{{Callee, Arity}};
  std::map<va_t, int> TotalArity{{Callee, Arity}};
  recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);
  return Func;
}

TEST(MedCallingConvValueClosure, ReachesReverseBlockOrderChain) {
  MedVar Seed = temp(1, 0, 4, Arch::X86);
  MedVar Mid = temp(2, 0, 4, Arch::X86);
  MedVar End = temp(3, 0, 4, Arch::X86);

  MedFunc Func;
  Func.Blocks.resize(2);
  Func.Blocks[0].Ops.push_back(unary(NdOp::COPY, End, Mid));
  Func.Blocks[1].Ops.push_back(unary(NdOp::COPY, Mid, Seed));

  auto Values =
      computeForwardValueClosure(Func, Seed, [](const MedOp &Op, unsigned I) {
        return Op.Opcode == NdOp::COPY && I == 0;
      });

  EXPECT_TRUE(containsValue(Values, Mid));
  EXPECT_TRUE(containsValue(Values, End));
}

TEST(MedCallingConvValueClosure, TerminatesOnPhiCycle) {
  MedVar Seed = temp(1, 0, 4, Arch::X86);
  MedVar Merged = temp(2, 0, 4, Arch::X86);
  MedVar Backedge = temp(3, 0, 4, Arch::X86);

  MedFunc Func;
  Func.Blocks.resize(2);
  Func.Blocks[0].Phis.push_back({Merged, {{0, Seed}, {1, Backedge}}});
  Func.Blocks[1].Ops.push_back(unary(NdOp::COPY, Backedge, Merged));

  auto Values =
      computeForwardValueClosure(Func, Seed, [](const MedOp &Op, unsigned I) {
        return Op.Opcode == NdOp::COPY && I == 0;
      });

  EXPECT_TRUE(containsValue(Values, Merged));
  EXPECT_TRUE(containsValue(Values, Backedge));
}

TEST(MedCallingConvValueClosure, StopsAtNonForwardingOperation) {
  MedVar Seed = temp(1, 0, 4, Arch::X86);
  MedVar Product = temp(2, 0, 4, Arch::X86);

  MedFunc Func;
  Func.Blocks.resize(1);
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_MULT, Product, Seed, MedVar::makeConst(2, 4)));

  auto Values =
      computeForwardValueClosure(Func, Seed, [](const MedOp &Op, unsigned I) {
        return Op.Opcode == NdOp::COPY && I == 0;
      });

  EXPECT_FALSE(containsValue(Values, Product));
}

TEST(MedCallingConvValueFlow, FindsNarrowUseThroughBranchPhi) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  uint64_t ParamReg = TRI.IntParamRegs.front();
  MedVar LiveIn = reg(1, 0, 4, ParamReg, TheArch);
  MedVar BranchCopy = reg(1, 1, 4, ParamReg, TheArch);
  MedVar Merged = reg(1, 2, 4, ParamReg, TheArch);

  MedFunc Func;
  Func.Blocks.resize(3);
  addLiveIn(Func.Blocks[0], LiveIn);
  Func.Blocks[1].Ops.push_back(unary(NdOp::COPY, BranchCopy, LiveIn));
  Func.Blocks[2].Phis.push_back({Merged, {{0, LiveIn}, {1, BranchCopy}}});
  Func.Blocks[2].Ops.push_back(binary(NdOp::INT_ADD,
                                      reg(1, 3, 4, ParamReg, TheArch), Merged,
                                      MedVar::makeConst(1, 4)));

  EXPECT_EQ(findFirstUseSize(Func, ParamReg, TRI), 4);
}

TEST(MedCallingConvValueFlow, BoundsLoopPhiThroughWidthViews) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  uint64_t ParamReg = TRI.IntParamRegs.front();
  MedVar LiveIn = reg(1, 0, 8, ParamReg, TheArch);
  MedVar LowWord = temp(10, 0, 4, TheArch);
  MedVar Extended = temp(11, 0, 8, TheArch);
  MedVar Merged = temp(12, 0, 8, TheArch);
  MedVar Backedge = temp(13, 0, 8, TheArch);

  MedFunc Func;
  Func.Blocks.resize(2);
  addLiveIn(Func.Blocks[0], LiveIn);
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::SUBBYTES, LowWord, LiveIn, MedVar::makeConst(0, 8)));
  Func.Blocks[0].Ops.push_back(unary(NdOp::INT_SEXT, Extended, LowWord));
  Func.Blocks[1].Phis.push_back({Merged, {{0, Extended}, {1, Backedge}}});
  Func.Blocks[1].Ops.push_back(unary(NdOp::COPY, Backedge, Merged));
  Func.Blocks[1].Ops.push_back(binary(NdOp::INT_ADD, temp(14, 0, 8, TheArch),
                                      Merged, MedVar::makeConst(1, 8)));

  EXPECT_EQ(findFirstUseSize(Func, ParamReg, TRI), 4);
}

TEST(MedCallingConvValueFlow, StopsAtRealTransformation) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  uint64_t ParamReg = TRI.IntParamRegs.front();
  MedVar LiveIn = reg(1, 0, 8, ParamReg, TheArch);
  MedVar NarrowInput = LiveIn;
  NarrowInput.Size = 4;
  MedVar Transformed = reg(1, 1, 8, ParamReg, TheArch);

  MedFunc Func;
  Func.Blocks.resize(1);
  addLiveIn(Func.Blocks[0], LiveIn);
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_ADD, Transformed, NarrowInput, MedVar::makeConst(1, 4)));
  Func.Blocks[0].Ops.push_back(binary(NdOp::INT_MULT, temp(10, 0, 8, TheArch),
                                      Transformed, MedVar::makeConst(2, 8)));

  EXPECT_EQ(findFirstUseSize(Func, ParamReg, TRI), 4);
}

TEST(MedCallingConvValueFlow, RenamedEntryCopyKeepsIncomingReads) {
  // A register also live into an SEH handler root gets a renamed entry copy
  // (`COPY RCX.1 = RCX`), and copy propagation leaves the body reading the
  // incoming value.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  uint64_t ParamReg = TRI.IntParamRegs.front();
  MedVar LiveIn = reg(1, 0, 8, ParamReg, TheArch);
  MedVar NarrowInput = LiveIn;
  NarrowInput.Size = 4;

  MedFunc Func;
  Func.Blocks.resize(1);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, reg(1, 1, 8, ParamReg, TheArch), LiveIn));
  Func.Blocks[0].Ops.push_back(binary(NdOp::INT_ADD, temp(10, 0, 4, TheArch),
                                      NarrowInput, MedVar::makeConst(1, 4)));

  EXPECT_EQ(findFirstUseSize(Func, ParamReg, TRI), 4);
}

TEST(MedCallingConvValueFlow, LoadAddressUsesPointerWidth) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  uint64_t ParamReg = TRI.IntParamRegs.front();
  MedVar LiveIn = reg(1, 0, 8, ParamReg, TheArch);

  MedFunc Func;
  Func.Blocks.resize(1);
  addLiveIn(Func.Blocks[0], LiveIn);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::LOAD, reg(2, 0, 4, ParamReg, TheArch), LiveIn));

  EXPECT_EQ(findFirstUseSize(Func, ParamReg, TRI), TRI.PointerSize);
}

TEST(MedCallingConvValueFlow, RecoveredCallsConsumeTheEntryBytesTheyForward) {
  for (Arch Target : {Arch::X64, Arch::ARM, Arch::AArch64, Arch::MIPS32,
                      Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    const auto &TRI = getTargetRegInfo(Target);
    const auto ParamReg = TRI.integerParamRegs(BinaryFormat::ELF).front();
    const auto LiveIn = reg(1, 0, TRI.FullRegWidth, ParamReg, Target);
    for (unsigned Kind = 0; Kind != 6; ++Kind) {
      SCOPED_TRACE(Kind);
      MedFunc Func;
      Func.Blocks.resize(1);
      auto &Block = Func.Blocks.front();
      Block.Id = 0;
      addLiveIn(Block, LiveIn);
      auto Byte = LiveIn;
      Byte.Size = 1;
      MedOp Spill;
      Spill.Opcode = NdOp::STORE;
      Spill.addInput(MedVar::makeConst(0x8000, TRI.PointerSize));
      Spill.addInput(Byte);
      Block.Ops.push_back(Spill);
      MedVar Argument = LiveIn;
      unsigned Expected = TRI.FullRegWidth;
      if (Kind == 1) {
        Argument.Size = 2;
        Expected = 2;
      } else if (Kind == 2) {
        const auto Low = temp(10, 0, 2, Target);
        Argument = temp(11, 0, TRI.FullRegWidth, Target);
        Block.Ops.push_back(binary(NdOp::SUBBYTES, Low, LiveIn,
                                   MedVar::makeConst(0, TRI.PointerSize)));
        Block.Ops.push_back(unary(NdOp::INT_SEXT, Argument, Low));
        Expected = 2;
      } else if (Kind == 3) {
        Argument.SSAVer = 1;
        Block.Ops.push_back(unary(NdOp::COPY, Argument,
                                  MedVar::makeConst(7, TRI.FullRegWidth)));
        Expected = 1;
      } else if (Kind == 4) {
        Argument = MedVar::makeUnspecified(TRI.FullRegWidth, Target);
        Expected = 1;
      } else if (Kind == 5) {
        Expected = 2;
      }
      MedCallInfo Info;
      Info.BlockId = Block.Id;
      Info.OpIdx = static_cast<int>(Block.Ops.size());
      Info.Args = {Argument};
      if (Kind >= 4)
        Info.ArgReadBytes = {2};
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.addInput(MedVar::makeConst(0x2000, TRI.PointerSize));
      Block.Ops.push_back(Call);
      Func.CallInfos.push_back(Info);
      EXPECT_EQ(findFirstUseSize(Func, ParamReg, TRI), Expected);
    }
  }
}

TEST(TargetRegInfo, AArch64PartiallyPreservesV8ThroughV15) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::AArch64);

  EXPECT_TRUE(TRI.isCallPreserved(TRI.VecRegBase + 9 * TRI.VecRegStride, 8));
  EXPECT_FALSE(TRI.isCallPreserved(TRI.VecRegBase + 9 * TRI.VecRegStride, 16));
  EXPECT_FALSE(TRI.isCallPreserved(TRI.VecRegBase, 8));
  EXPECT_EQ(
      TRI.callPreservedPrefixSize(TRI.VecRegBase + 9 * TRI.VecRegStride, 4), 4);
  EXPECT_EQ(
      TRI.callPreservedPrefixSize(TRI.VecRegBase + 9 * TRI.VecRegStride, 16),
      8);
  EXPECT_EQ(TRI.callPreservedPrefixSize(TRI.VecRegBase, 16), 0);
}

TEST(TargetRegInfo, ARM32PreservesD8ThroughD15Views) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::ARM);

  EXPECT_TRUE(TRI.isCallPreserved(TRI.VecRegBase + 8 * TRI.VecRegStride, 8));
  EXPECT_TRUE(TRI.isCallPreserved(TRI.VecRegBase + 8 * TRI.VecRegStride, 16));
  EXPECT_FALSE(TRI.isCallPreserved(TRI.VecRegBase + 7 * TRI.VecRegStride, 8));
  EXPECT_FALSE(TRI.isCallPreserved(TRI.VecRegBase + 6 * TRI.VecRegStride, 16));
  EXPECT_FALSE(TRI.isCallPreserved(TRI.VecRegBase + 15 * TRI.VecRegStride, 16));
}

TEST(TargetRegInfo, I386CallRangesDoNotPromiseAnUnchangedStackPointer) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(::testing::Message()
                   << unsigned(Target) << ':' << unsigned(Format));
      const auto &TRI = getTargetRegInfo(Target);
      const auto Ranges = TRI.callPreservedRanges(Format);
      auto Has = [&](uint64_t Register) {
        return llvm::any_of(Ranges, [&](const auto &Range) {
          return Range.Offset <= Register &&
                 Register + TRI.PointerSize <= Range.Offset + Range.Bytes;
        });
      };
      EXPECT_EQ(Has(TRI.StackPointer), Target != Arch::X86);
      EXPECT_TRUE(Has(TRI.FramePointer));
    }
}

TEST(TargetRegInfo, EnumeratesPartialVectorCallPreservation) {
  auto HasRange = [](llvm::ArrayRef<TargetRegisterRange> Ranges,
                     uint64_t Offset, uint16_t Bytes) {
    return llvm::any_of(Ranges, [&](const TargetRegisterRange &Range) {
      return Range.Offset == Offset && Range.Bytes == Bytes;
    });
  };

  const TargetRegInfo &A64 = getTargetRegInfo(Arch::AArch64);
  std::vector<TargetRegisterRange> A64Ranges =
      A64.callPreservedRanges(BinaryFormat::ELF);
  EXPECT_TRUE(HasRange(A64Ranges, A64.VecRegBase + 8 * A64.VecRegStride, 8));
  EXPECT_TRUE(HasRange(A64Ranges, A64.VecRegBase + 15 * A64.VecRegStride, 8));
  EXPECT_FALSE(HasRange(A64Ranges, A64.VecRegBase + 7 * A64.VecRegStride, 8));

  const TargetRegInfo &ARM = getTargetRegInfo(Arch::ARM);
  std::vector<TargetRegisterRange> ARMRanges =
      ARM.callPreservedRanges(BinaryFormat::ELF);
  EXPECT_TRUE(HasRange(ARMRanges, ARM.VecRegBase + 8 * ARM.VecRegStride, 8));
  EXPECT_TRUE(HasRange(ARMRanges, ARM.VecRegBase + 15 * ARM.VecRegStride, 8));
}

TEST(TargetRegInfo, EnumeratesWin64CallPreservation) {
  auto HasRange = [](llvm::ArrayRef<TargetRegisterRange> Ranges,
                     uint64_t Offset, uint16_t Bytes) {
    return llvm::any_of(Ranges, [&](const TargetRegisterRange &Range) {
      return Range.Offset == Offset && Range.Bytes == Bytes;
    });
  };

  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  std::vector<TargetRegisterRange> Ranges =
      TRI.callPreservedRanges(BinaryFormat::COFF);
  EXPECT_TRUE(HasRange(Ranges, x86reg::RSI, 8));
  EXPECT_TRUE(HasRange(Ranges, x86reg::RDI, 8));
  EXPECT_TRUE(HasRange(Ranges, x86reg::XMM6, 16));
  EXPECT_TRUE(HasRange(Ranges, x86reg::XMM15, 16));
  EXPECT_FALSE(HasRange(Ranges, x86reg::XMM5, 16));
}

TEST(TargetRegInfo, Win64QueriesMatchItsEnumeratedPreservation) {
  // Call liveness asks per register view; it must agree with the ranges.
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  EXPECT_TRUE(TRI.isCallPreserved(x86reg::RDI, 8, BinaryFormat::COFF));
  EXPECT_TRUE(TRI.isCallPreserved(x86reg::RSI, 4, BinaryFormat::COFF));
  EXPECT_TRUE(TRI.isCallPreserved(x86reg::RSI + 1, 1, BinaryFormat::COFF));
  EXPECT_FALSE(TRI.isCallPreserved(x86reg::RDI, 8, BinaryFormat::ELF));
  EXPECT_FALSE(TRI.isCallPreserved(x86reg::RDX, 8, BinaryFormat::COFF));
  EXPECT_TRUE(TRI.isCallPreserved(x86reg::RBX, 8, BinaryFormat::ELF));
  EXPECT_TRUE(TRI.isCallPreserved(x86reg::XMM6, 16, BinaryFormat::COFF));
  EXPECT_EQ(TRI.callPreservedPrefixSize(x86reg::XMM15, 32, BinaryFormat::COFF),
            16);
  EXPECT_EQ(TRI.callPreservedPrefixSize(x86reg::XMM5, 16, BinaryFormat::COFF),
            0);
  EXPECT_EQ(TRI.callPreservedPrefixSize(x86reg::XMM6, 16, BinaryFormat::ELF),
            0);
}

TEST(TargetRegInfo, Win64APXPreservationMatchesCompleteByteViews) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  for (auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    const auto Ranges = TRI.callPreservedRanges(Format);
    for (unsigned Index = 0; Index != 16; ++Index) {
      const auto Reg = x86reg::extendedGeneralReg(Index);
      const bool Expected = Format == BinaryFormat::COFF && Index >= 14;
      const auto Count = std::count_if(
          Ranges.begin(), Ranges.end(), [&](const TargetRegisterRange &Range) {
            return Range.Offset == Reg && Range.Bytes == 8;
          });
      EXPECT_EQ(Count, Expected ? 1 : 0) << Index;
      for (uint16_t Size = 1; Size <= 8; ++Size)
        for (unsigned Byte = 0; Byte + Size <= 8; ++Byte) {
          SCOPED_TRACE(::testing::Message()
                       << Index << ':' << Byte << ':' << Size);
          EXPECT_EQ(TRI.callPreservedPrefixSize(Reg + Byte, Size, Format),
                    Expected ? Size : 0);
          EXPECT_EQ(TRI.isCallPreserved(Reg + Byte, Size, Format), Expected);
        }
    }
  }
  const auto &X86 = getTargetRegInfo(Arch::X86);
  for (auto Reg : {x86reg::R30, x86reg::R31}) {
    EXPECT_FALSE(X86.isCallPreserved(Reg, 4, BinaryFormat::COFF));
    EXPECT_FALSE(TRI.isCallPreserved(Reg, 8));
  }
}

TEST(TargetRegInfo, Win64ExtraPreservationRejectsCrossSlotAndWrappedViews) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  for (auto Reg : {x86reg::RSI, x86reg::RDI, x86reg::R30, x86reg::R31}) {
    EXPECT_EQ(TRI.callPreservedPrefixSize(Reg, 9, BinaryFormat::COFF), 0);
    EXPECT_EQ(TRI.callPreservedPrefixSize(Reg + 7, 2, BinaryFormat::COFF), 0);
    EXPECT_EQ(TRI.callPreservedPrefixSize(Reg + 7, 1, BinaryFormat::COFF), 1);
  }
  EXPECT_EQ(TRI.callPreservedPrefixSize(x86reg::R29, 8, BinaryFormat::COFF), 0);
  EXPECT_EQ(
      TRI.callPreservedPrefixSize(x86reg::TileBase, 8, BinaryFormat::COFF), 0);
  for (unsigned Delta = 0; Delta != 16; ++Delta)
    for (uint16_t Size = 1; Size <= 16; ++Size) {
      const auto Offset = UINT64_MAX - Delta;
      SCOPED_TRACE(::testing::Message() << Delta << ':' << Size);
      EXPECT_EQ(TRI.callPreservedPrefixSize(Offset, Size, BinaryFormat::COFF),
                0);
      EXPECT_FALSE(TRI.isCallPreserved(Offset, Size, BinaryFormat::COFF));
    }
}

TEST(LowToMedX64CallingConv, APXPreservationTracksTheSelectedCallABI) {
  for (auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (auto Reg : {x86reg::R29, x86reg::R30, x86reg::R31}) {
      SCOPED_TRACE(::testing::Message() << unsigned(Format) << ':' << Reg);
      const bool Preserved = Format == BinaryFormat::COFF && Reg != x86reg::R29;
      constexpr uint64_t Value = UINT64_C(0x1122334455667788);
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "apx_call_preservation";
      Low.Blocks.resize(1);
      auto &Block = Low.Blocks[0];
      Block.Id = 0;
      Block.StartAddr = 0x1000;
      Block.EndAddr = 0x1010;
      auto Copy = [&](NdVar Dst, NdVar Src, va_t Address) {
        LowOp Op;
        Op.Opcode = NdOp::COPY;
        Op.Addr = Address;
        Op.Output = Dst;
        Op.addInput(Src);
        Block.Ops.push_back(Op);
      };
      Copy(NdVar::reg(Reg, 8), NdVar::cst(Value, 8), 0x1000);
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = 0x1004;
      Call.addInput(NdVar::cst(0x2000, 8));
      Block.Ops.push_back(Call);
      Copy(NdVar::reg(x86reg::RAX, 8), NdVar::reg(Reg, 8), 0x1008);
      LowOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = 0x100C;
      Return.addInput(NdVar::reg(x86reg::RAX, 8));
      Block.Ops.push_back(Return);
      auto Med = LowToMedConverter().convert(Low, Arch::X64, Format);
      const MedOp *Use = nullptr;
      for (const auto &B : Med.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::COPY && Op.Output.Kind == MedVar::Reg &&
              Op.Output.RegOff == x86reg::RAX && Op.NumInputs == 1)
            Use = &Op;
      ASSERT_NE(Use, nullptr);
      EXPECT_EQ(Use->Inputs[0].isConst(), Preserved);
      if (Preserved)
        EXPECT_EQ(Use->Inputs[0].ConstVal, Value);
      const bool Clobbered =
          std::any_of(Med.CallClobbers.begin(), Med.CallClobbers.end(),
                      [&](const MedCallClobber &Clobber) {
                        return Clobber.Value.RegOff == Reg;
                      });
      EXPECT_EQ(Clobbered, !Preserved);
      EXPECT_TRUE(verifyMedFunc(Med, "apx-call-preservation"));
    }
}

TEST(TargetRegInfo, SelectsIntegerArgumentRegistersFromImageFormat) {
  const TargetRegInfo &X64 = getTargetRegInfo(Arch::X64);
  const llvm::ArrayRef<uint64_t> Win64Args =
      X64.integerParamRegs(BinaryFormat::COFF);
  EXPECT_EQ(Win64Args, X64.Win64ParamRegs);
  ASSERT_GE(Win64Args.size(), 3u);
  EXPECT_EQ(Win64Args[0], x86reg::RCX);
  EXPECT_EQ(Win64Args[1], x86reg::RDX);
  EXPECT_EQ(Win64Args[2], x86reg::R8);
  EXPECT_EQ(X64.integerParamRegs(BinaryFormat::ELF), X64.IntParamRegs);
  EXPECT_EQ(X64.integerParamRegs(BinaryFormat::MachO), X64.IntParamRegs);
  const TargetRegInfo &X86 = getTargetRegInfo(Arch::X86);
  EXPECT_EQ(X86.integerParamRegs(BinaryFormat::COFF), X86.IntParamRegs);
  const TargetRegInfo &A64 = getTargetRegInfo(Arch::AArch64);
  EXPECT_EQ(A64.integerParamRegs(BinaryFormat::COFF), A64.IntParamRegs);
}

TEST(LowToMedX64CallingConv, Win64HomeLoadsAreNotStackParameters) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  LowFunc Low;
  Low.Entry = 0x140001000;
  Low.Name = "win64_homes";
  Low.Blocks.resize(1);
  LowBlock &Block = Low.Blocks[0];
  Block.Id = 0;
  Block.StartAddr = 0x140001000;
  Block.EndAddr = 0x140001020;

  auto LiveIn = [&](uint64_t Reg) {
    LowOp Op;
    Op.Opcode = NdOp::COPY;
    Op.Addr = 0x140001000;
    Op.Output = NdVar::reg(Reg, 8);
    Op.addInput(NdVar::reg(Reg, 8));
    Block.Ops.push_back(Op);
  };
  LiveIn(x86reg::RCX);
  LiveIn(x86reg::RDX);
  LiveIn(x86reg::R8);
  LiveIn(x86reg::R9);

  NdVar Home = NdVar::tmp(1, 8);
  LowOp Lea;
  Lea.Opcode = NdOp::INT_ADD;
  Lea.Addr = 0x140001004;
  Lea.Output = Home;
  Lea.addInput(NdVar::reg(TRI.StackPointer, 8));
  Lea.addInput(NdVar::cst(8, 8));
  Block.Ops.push_back(Lea);

  LowOp Save;
  Save.Opcode = NdOp::STORE;
  Save.Addr = 0x140001008;
  Save.addInput(Home);
  Save.addInput(NdVar::reg(x86reg::RBX, 8));
  Block.Ops.push_back(Save);

  NdVar Restored = NdVar::tmp(2, 8);
  LowOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Addr = 0x14000100c;
  Load.Output = Restored;
  Load.addInput(Home);
  Block.Ops.push_back(Load);

  LowOp Use;
  Use.Opcode = NdOp::INT_ADD;
  Use.Addr = 0x140001010;
  Use.Output = NdVar::reg(x86reg::RAX, 8);
  Use.addInput(NdVar::reg(x86reg::RCX, 8));
  Use.addInput(Restored);
  Block.Ops.push_back(Use);

  LowOp Ret;
  Ret.Opcode = NdOp::RETURN;
  Ret.Addr = 0x140001014;
  Ret.addInput(NdVar::reg(x86reg::RAX, 8));
  Block.Ops.push_back(Ret);

  MedFunc Med = LowToMedConverter().convert(Low, TheArch, BinaryFormat::COFF);
  ASSERT_EQ(Med.CC, CallingConv::Win64);
  ASSERT_EQ(Med.Params.size(), 4u) << Med.Params.size();
  EXPECT_EQ(Med.Params[0].RegOff, x86reg::RCX);
  EXPECT_EQ(Med.Params[1].RegOff, x86reg::RDX);
  EXPECT_EQ(Med.Params[2].RegOff, x86reg::R8);
  EXPECT_EQ(Med.Params[3].RegOff, x86reg::R9);
}

TEST(LowToMedX64CallingConv, Win64CoffKeepsRsiRdiAcrossCall) {
  constexpr Arch TheArch = Arch::X64;
  LowFunc Low;
  Low.Entry = 0x140001000;
  Low.Name = "win64_rsi_rdi";
  Low.Blocks.resize(1);
  LowBlock &Block = Low.Blocks[0];
  Block.Id = 0;
  Block.StartAddr = 0x140001000;
  Block.EndAddr = 0x140001030;

  auto Copy = [&](NdVar Dst, NdVar Src, va_t Addr) {
    LowOp Op;
    Op.Opcode = NdOp::COPY;
    Op.Addr = Addr;
    Op.Output = Dst;
    Op.addInput(Src);
    Block.Ops.push_back(Op);
  };
  Copy(NdVar::reg(x86reg::RSI, 8), NdVar::cst(0x111, 8), 0x140001000);
  Copy(NdVar::reg(x86reg::RDI, 8), NdVar::cst(0x222, 8), 0x140001004);
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x140001010;
  Call.addInput(NdVar::cst(0x140002000, 8));
  Block.Ops.push_back(Call);
  Copy(NdVar::reg(x86reg::RAX, 8), NdVar::reg(x86reg::RSI, 8), 0x140001018);
  LowOp Store;
  Store.Opcode = NdOp::STORE;
  Store.Addr = 0x14000101C;
  Store.addInput(NdVar::reg(x86reg::RSP, 8));
  Store.addInput(NdVar::reg(x86reg::RDI, 8));
  Block.Ops.push_back(Store);
  LowOp Ret;
  Ret.Opcode = NdOp::RETURN;
  Ret.Addr = 0x14000101C;
  Ret.addInput(NdVar::reg(x86reg::RAX, 8));
  Block.Ops.push_back(Ret);

  MedFunc Med = LowToMedConverter().convert(Low, TheArch, BinaryFormat::COFF);
  const MedOp *RaxUse = nullptr;
  const MedOp *RdiStore = nullptr;
  for (const MedBlock &Blk : Med.Blocks)
    for (const MedOp &Op : Blk.Ops) {
      if (Op.Opcode == NdOp::COPY && Op.Output.RegOff == x86reg::RAX &&
          Op.NumInputs >= 1)
        RaxUse = &Op;
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2)
        RdiStore = &Op;
    }
  ASSERT_NE(RaxUse, nullptr);
  ASSERT_NE(RdiStore, nullptr);
  EXPECT_TRUE(RaxUse->Inputs[0].isConst());
  EXPECT_EQ(RaxUse->Inputs[0].ConstVal, 0x111u);
  EXPECT_TRUE(RdiStore->Inputs[1].isConst());
  EXPECT_EQ(RdiStore->Inputs[1].ConstVal, 0x222u);
  for (const MedCallClobber &Clobber : Med.CallClobbers) {
    EXPECT_NE(Clobber.Value.RegOff, x86reg::RSI);
    EXPECT_NE(Clobber.Value.RegOff, x86reg::RDI);
  }
}

TEST(TargetRegInfo, X86UsesSysVCalleeSavedRegisters) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X86);

  EXPECT_TRUE(TRI.isCallPreserved(x86reg::RBX, 4));
  EXPECT_TRUE(TRI.isCallPreserved(x86reg::RBP, 4));
  EXPECT_TRUE(TRI.isCallPreserved(x86reg::RSI, 4));
  EXPECT_TRUE(TRI.isCallPreserved(x86reg::RDI, 4));
  EXPECT_FALSE(TRI.isCallPreserved(x86reg::RAX, 4));
  EXPECT_FALSE(TRI.isCallPreserved(x86reg::RCX, 4));
  EXPECT_FALSE(TRI.isCallPreserved(x86reg::RDX, 4));
}

TEST(TargetRegInfo, X86DoesNotInventX64GPRContainers) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X86);

  EXPECT_EQ(TRI.FullRegWidth, 4u);
  EXPECT_FALSE(TRI.writeZeroExtends(x86reg::RAX, 4));
  EXPECT_FALSE(TRI.writeZeroExtends(x86reg::RSP, 4));
  EXPECT_EQ(TRI.findWideReg(x86reg::RAX, 4),
            std::make_pair(x86reg::RAX, uint16_t{4}));
  EXPECT_EQ(TRI.findWideReg(x86reg::RSP, 4),
            std::make_pair(x86reg::RSP, uint16_t{4}));

  // SIMD registers retain their architecture-independent XMM/YMM/ZMM
  // container hierarchy even though an i386 integer register is only four
  // bytes wide.
  EXPECT_EQ(TRI.findWideReg(x86reg::XMM0, 16),
            std::make_pair(x86reg::XMM0, uint16_t{64}));
}

TEST(MedABIPass, ForwardedLiveInKeepsParameterProvenance) {
  constexpr Arch TheArch = Arch::ARM;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "forwarded_live_in";
  Func.Blocks.resize(1);
  Func.Blocks[0].Id = 0;

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = reg(1, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  Func.Blocks[0].Ops.push_back(Call);

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Call.Output);
  Func.Blocks[0].Ops.push_back(Return);

  const std::map<va_t, std::string> Names{{Callee, "callee"}};
  std::map<va_t, int> RegArity{{Callee, 2}};
  std::map<va_t, int> TotalArity{{Callee, 2}};
  recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

  ASSERT_EQ(Func.Params.size(), 2u);
  EXPECT_EQ(Func.Params[0].Kind, MedVar::Param);
  EXPECT_EQ(Func.Params[0].RegOff, TRI.IntParamRegs[0]);
  EXPECT_EQ(Func.Params[1].Kind, MedVar::Param);
  EXPECT_EQ(Func.Params[1].RegOff, TRI.IntParamRegs[1]);
  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 2u);
  EXPECT_EQ(Func.CallInfos[0].Args[0].Kind, MedVar::Param);
  EXPECT_EQ(Func.CallInfos[0].Args[0].RegOff, TRI.IntParamRegs[0]);
  EXPECT_EQ(Func.CallInfos[0].Args[1].Kind, MedVar::Param);
  EXPECT_EQ(Func.CallInfos[0].Args[1].RegOff, TRI.IntParamRegs[1]);
}

// A pair-aligned convention passes a `double` on the stack in two slots that
// one aligned store fills (AAPCS soft float `vstr d0, [sp]`, MIPS o32 `sdc1`).
// The call block's scan splits that store into the slot lanes. Neither a loop
// around the call nor an unproven later slot makes those lanes unknown.
TEST(MedABIPass, PairAlignedWideStackStoreKeepsItsLanes) {
  for (Arch A : {Arch::ARM, Arch::MIPS32, Arch::MIPS32EL})
    for (bool Loop : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(Loop);
      const TargetRegInfo &TRI = getTargetRegInfo(A);
      const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
      ASSERT_EQ(Layout.Registers.size(), 4u);
      ASSERT_EQ(Layout.SlotBytes, 4);
      MedFunc F;
      F.Entry = 0x1000;
      F.Blocks.resize(Loop ? 3 : 1);
      for (unsigned I = 0; I < F.Blocks.size(); ++I) {
        F.Blocks[I].Id = I;
        F.Blocks[I].StartAddr = F.Entry + 16 * I;
      }
      if (Loop) {
        F.Blocks[0].Succs = {1};
        F.Blocks[1].Preds = {0, 1};
        F.Blocks[1].Succs = {1, 2};
        F.Blocks[2].Preds = {1};
      }
      const MedVar SP = reg(200, 1, 4, TRI.StackPointer, A);
      F.Blocks[0].Ops.push_back(unary(NdOp::COPY, SP, SP));
      auto &B = F.Blocks[Loop ? 1 : 0];
      // Without the loop, an earlier call ends the proof before the third
      // stack slot, which no store sets.
      if (!Loop)
        B.Ops.push_back(unary(NdOp::CALL, MedVar(),
                              MedVar::makeConst(0x3000, TRI.PointerSize)));
      const MedVar Address = temp(201, 1, 4, A);
      B.Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                             MedVar::makeConst(Layout.CallStackBase, 4)));
      const MedVar Wide = MedVar::makeConst(0x1122334455667788ull, 8);
      B.Ops.push_back(binary(NdOp::STORE, MedVar(), Address, Wide));
      for (unsigned I = 0; I < 4; ++I)
        B.Ops.push_back(unary(NdOp::COPY,
                              reg(100 + I, 1, 4, Layout.Registers[I], A),
                              MedVar::makeConst(47 + I, 4)));
      B.Ops.push_back(unary(NdOp::CALL, MedVar(),
                            MedVar::makeConst(0x2000, TRI.PointerSize)));
      BinaryImage Image;
      Image.Arch = A;
      Image.Bits = Bitness::Bits32;
      Image.Format = BinaryFormat::ELF;
      const int Total = Loop ? 6 : 7;
      std::map<va_t, int> RegArity{{0x2000, 4}, {0x3000, 0}},
          TotalArity{{0x2000, Total}, {0x3000, 0}};
      recoverCallAbi(F, A, {{0x2000, "takes_a_double"}, {0x3000, "opaque"}},
                     &Image, &RegArity, &TotalArity);
      const auto Call =
          std::find_if(F.CallInfos.begin(), F.CallInfos.end(),
                       [](const auto &C) { return C.TargetAddr == 0x2000; });
      ASSERT_NE(Call, F.CallInfos.end());
      ASSERT_EQ(Call->Args.size(), size_t(Total));
      for (unsigned I = 0; I < 4; ++I) {
        ASSERT_TRUE(Call->Args[I].isConst());
        EXPECT_EQ(Call->Args[I].ConstVal, 47 + I);
      }
      // Each stack slot takes its four bytes of the stored double.
      for (unsigned Lane = 0; Lane < 2; ++Lane) {
        SCOPED_TRACE(Lane);
        const MedVar &Arg = Call->Args[4 + Lane];
        const MedOp *Def = nullptr;
        if (Arg.Kind == MedVar::Temp)
          for (const auto &Block : F.Blocks)
            for (const auto &Op : Block.Ops)
              if (Op.Output.Kind == MedVar::Temp && Op.Output.Id == Arg.Id)
                Def = &Op;
        EXPECT_NE(Def, nullptr) << "argument kind " << int(Arg.Kind);
        if (!Def)
          continue;
        EXPECT_EQ(Def->Opcode, NdOp::SUBBYTES);
        ASSERT_EQ(Def->NumInputs, 2u);
        EXPECT_TRUE(Def->Inputs[0].isConst());
        EXPECT_EQ(Def->Inputs[0].ConstVal, Wide.ConstVal);
        ASSERT_TRUE(Def->Inputs[1].isConst());
        EXPECT_EQ(Def->Inputs[1].ConstVal,
                  4u * (archLittleEndian(A) ? Lane : 1u - Lane));
      }
      if (!Loop)
        EXPECT_EQ(Call->Args[6].Kind, MedVar::Unspecified);
    }
}

TEST(MedABIPass, DirectStackWordsUseTheirLastWriterPerByte) {
  enum class Tail { None, Whole, SecondHalf };
  const auto Check = [](Arch A, Tail Write) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    SCOPED_TRACE(static_cast<unsigned>(Write));
    const auto &TRI = getTargetRegInfo(A);
    const auto Format = A == Arch::X64       ? BinaryFormat::COFF
                        : A == Arch::AArch64 ? BinaryFormat::MachO
                                             : BinaryFormat::ELF;
    const auto Layout = TRI.integerArgumentLayout(Format);
    ASSERT_EQ(Layout.SlotBytes, 8u);
    const int Count = static_cast<int>(Layout.Registers.size());
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    auto &B = F.Blocks[0];
    B.Id = 0;
    B.StartAddr = F.Entry;
    const MedVar SP = reg(200, 1, TRI.PointerSize, TRI.StackPointer, A);
    B.Ops.push_back(unary(NdOp::COPY, SP, SP));
    int NextId = 201;
    const auto Store = [&](unsigned Offset, uint64_t Value, uint16_t Bytes) {
      const MedVar Address = temp(NextId++, 1, TRI.PointerSize, A);
      B.Ops.push_back(binary(
          NdOp::INT_ADD, Address, SP,
          MedVar::makeConst(Layout.CallStackBase + Offset, TRI.PointerSize)));
      B.Ops.push_back(
          binary(NdOp::STORE, {}, Address, MedVar::makeConst(Value, Bytes)));
    };
    Store(0, 0x11, 4);
    Store(4, 0x22, 4);
    constexpr uint64_t Word = 0x123456789abcdef0ULL;
    if (Write != Tail::None)
      Store(0, Word, 8);
    if (Write == Tail::SecondHalf)
      Store(4, 0x33, 4);
    for (int I = 0; I < Count; ++I)
      B.Ops.push_back(unary(NdOp::COPY,
                            reg(100 + I, 1, 8, Layout.Registers[I], A),
                            MedVar::makeConst(47 + I, 8)));
    B.Ops.push_back(
        unary(NdOp::CALL, {}, MedVar::makeConst(0x2000, TRI.PointerSize)));
    BinaryImage Image;
    Image.Arch = A;
    Image.Bits = TRI.PointerSize == 8 ? Bitness::Bits64 : Bitness::Bits32;
    Image.Format = Format;
    std::map<va_t, int> RegArity{{0x2000, Count}},
        TotalArity{{0x2000, Count + 1}};
    recoverCallAbi(F, A, {{0x2000, "takes_word"}}, &Image, &RegArity,
                   &TotalArity);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos[0].Args;
    ASSERT_EQ(Args.size(), size_t(Count + 1));
    const auto &Last = Args.back();
    ASSERT_EQ(Last.Size, 8u);
    if (Write == Tail::Whole) {
      ASSERT_TRUE(Last.isConst());
      EXPECT_EQ(Last.ConstVal, Word);
      return;
    }
    const auto Def = [&](const MedVar &V) -> const MedOp * {
      for (const auto &Op : B.Ops)
        if (V.Kind == MedVar::Temp && Op.Output.Kind == MedVar::Temp &&
            Op.Output.Id == V.Id)
          return &Op;
      return nullptr;
    };
    const auto *Pack = Def(Last);
    ASSERT_NE(Pack, nullptr);
    ASSERT_EQ(Pack->Opcode, NdOp::INT_OR);
    unsigned Shifted = 0;
    for (unsigned I : {0u, 1u}) {
      const auto *Half = Def(Pack->Inputs[I]);
      ASSERT_NE(Half, nullptr);
      const bool High = Half->Opcode == NdOp::INT_LEFT;
      if (High) {
        ++Shifted;
        ASSERT_EQ(Half->Inputs[1].ConstVal, 32u);
        Half = Def(Half->Inputs[0]);
        ASSERT_NE(Half, nullptr);
      }
      ASSERT_EQ(Half->Opcode, NdOp::INT_ZEXT);
      const auto &Value = Half->Inputs[0];
      ASSERT_EQ(Value.Size, 4u);
      const bool Second = High == archLittleEndian(A);
      if (Write == Tail::SecondHalf && !Second) {
        const auto *Slice = Def(Value);
        ASSERT_NE(Slice, nullptr);
        ASSERT_EQ(Slice->Opcode, NdOp::SUBBYTES);
        EXPECT_EQ(Slice->Inputs[0].ConstVal, Word);
        EXPECT_EQ(Slice->Inputs[1].ConstVal, High ? 4u : 0u);
      } else {
        ASSERT_TRUE(Value.isConst());
        EXPECT_EQ(Value.ConstVal, !Second               ? 0x11u
                                  : Write == Tail::None ? 0x22u
                                                        : 0x33u);
      }
    }
    EXPECT_EQ(Shifted, 1u);
  };
  for (Arch A : {Arch::AArch64, Arch::X64, Arch::MIPS64, Arch::MIPS64N32,
                 Arch::MIPS64N32EL})
    for (Tail Write : {Tail::None, Tail::Whole, Tail::SecondHalf})
      Check(A, Write);
}

TEST(MedABIPass, PairAlignedWideStackLanesIgnoreOlderPackedStores) {
  for (Arch A : {Arch::ARM, Arch::MIPS32, Arch::MIPS32EL})
    for (bool Complete : {false, true})
      for (bool LaterScalar : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(Complete);
        SCOPED_TRACE(LaterScalar);
        const auto &TRI = getTargetRegInfo(A);
        const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
        const bool MIPS = isMIPS(A);
        const int Total = MIPS ? 10 : 7;
        MedFunc F;
        F.Entry = 0x1000;
        F.Blocks.resize(1);
        auto &B = F.Blocks[0];
        B.Id = 0;
        B.StartAddr = F.Entry;
        const MedVar SP = reg(200, 1, 4, TRI.StackPointer, A);
        B.Ops.push_back(unary(NdOp::COPY, SP, SP));
        // Missing required slots must stop at this unknown write. Complete
        // setup must instead end the proof before reaching it.
        B.Ops.push_back(binary(NdOp::STORE, MedVar(), temp(201, 1, 4, A),
                               MedVar::makeConst(0xcc, 1)));
        int NextId = 202;
        const auto Store = [&](int64_t Offset, uint64_t Value, uint16_t Bytes) {
          const MedVar Address = temp(NextId++, 1, 4, A);
          B.Ops.push_back(
              binary(NdOp::INT_ADD, Address, SP, MedVar::makeConst(Offset, 4)));
          B.Ops.push_back(binary(NdOp::STORE, MedVar(), Address,
                                 MedVar::makeConst(Value, Bytes)));
        };
        Store(Layout.CallStackBase, 0xaa, 1);
        Store(Layout.CallStackBase + 1, 0xbb, 1);
        constexpr uint64_t FirstWide = 0x1122334455667788ull;
        constexpr uint64_t LastWide = 0x99aabbccddeeff00ull;
        Store(Layout.CallStackBase, FirstWide, 8);
        if (MIPS)
          Store(Layout.CallStackBase + 16, LastWide, 8);
        if (LaterScalar)
          Store(Layout.CallStackBase + (MIPS ? 16 : 0), 0x55, 4);
        if (Complete) {
          Store(Layout.CallStackBase + 8, 0x77, 4);
          if (MIPS)
            Store(Layout.CallStackBase + 12, 0x88, 4);
        }
        for (unsigned I = 0; I < 4; ++I)
          B.Ops.push_back(unary(NdOp::COPY,
                                reg(100 + I, 1, 4, Layout.Registers[I], A),
                                MedVar::makeConst(47 + I, 4)));
        B.Ops.push_back(unary(NdOp::CALL, MedVar(),
                              MedVar::makeConst(0x2000, TRI.PointerSize)));
        BinaryImage Image;
        Image.Arch = A;
        Image.Bits = Bitness::Bits32;
        Image.Format = BinaryFormat::ELF;
        std::map<va_t, int> RegArity{{0x2000, 4}}, TotalArity{{0x2000, Total}};
        recoverCallAbi(F, A, {{0x2000, "takes_stack_words"}}, &Image, &RegArity,
                       &TotalArity);
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &Args = F.CallInfos[0].Args;
        ASSERT_EQ(Args.size(), size_t(Total));
        for (unsigned Pair = 0; Pair < (MIPS ? 2u : 1u); ++Pair)
          for (unsigned Lane = 0; Lane < 2; ++Lane) {
            SCOPED_TRACE(Pair);
            SCOPED_TRACE(Lane);
            const auto &Arg = Args[4 + Pair * 4 + Lane];
            if (LaterScalar && Pair == (MIPS ? 1u : 0u) && Lane == 0) {
              EXPECT_TRUE(Arg.isConst());
              if (Arg.isConst())
                EXPECT_EQ(Arg.ConstVal, 0x55u);
              continue;
            }
            const auto Def = llvm::find_if(B.Ops, [&](const MedOp &Op) {
              return Arg.Kind == MedVar::Temp &&
                     Op.Output.Kind == MedVar::Temp && Op.Output.Id == Arg.Id;
            });
            ASSERT_NE(Def, B.Ops.end());
            EXPECT_EQ(Def->Opcode, NdOp::SUBBYTES);
            if (Def->Opcode != NdOp::SUBBYTES)
              continue;
            ASSERT_EQ(Def->NumInputs, 2u);
            ASSERT_TRUE(Def->Inputs[0].isConst());
            EXPECT_EQ(Def->Inputs[0].ConstVal, Pair ? LastWide : FirstWide);
            ASSERT_TRUE(Def->Inputs[1].isConst());
            EXPECT_EQ(Def->Inputs[1].ConstVal,
                      4u * (archLittleEndian(A) ? Lane : 1u - Lane));
          }
        if (!Complete) {
          EXPECT_EQ(Args[6].Kind, MedVar::Unspecified);
          if (MIPS)
            EXPECT_EQ(Args[7].Kind, MedVar::Unspecified);
        }
      }
}

TEST(MedABIPass, PairAlignedPredecessorWideStoreRequiresLaneEvidence) {
  for (Arch A : {Arch::ARM, Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    const auto &TRI = getTargetRegInfo(A);
    const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(2);
    for (unsigned I = 0; I != 2; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = F.Entry + 16 * I;
    }
    F.Blocks[0].Succs = {1};
    F.Blocks[1].Preds = {0};
    const MedVar SP = reg(200, 1, 4, TRI.StackPointer, A);
    auto &Setup = F.Blocks[0];
    Setup.Ops.push_back(unary(NdOp::COPY, SP, SP));
    for (unsigned I = 0; I != 2; ++I) {
      const MedVar Address = temp(201 + I, 1, 4, A);
      Setup.Ops.push_back(
          binary(NdOp::INT_ADD, Address, SP,
                 MedVar::makeConst(Layout.CallStackBase + I * 8, 4)));
      Setup.Ops.push_back(
          binary(NdOp::STORE, MedVar(), Address,
                 I ? MedVar::makeConst(7, 4)
                   : MedVar::makeConst(0x1122334455667788ull, 8)));
    }
    auto &CallBlock = F.Blocks[1];
    for (unsigned I = 0; I != 4; ++I)
      CallBlock.Ops.push_back(unary(NdOp::COPY,
                                    reg(100 + I, 1, 4, Layout.Registers[I], A),
                                    MedVar::makeConst(47 + I, 4)));
    CallBlock.Ops.push_back(unary(NdOp::CALL, MedVar(),
                                  MedVar::makeConst(0x2000, TRI.PointerSize)));
    BinaryImage Image;
    Image.Arch = A;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    std::map<va_t, int> RegArity{{0x2000, 4}}, TotalArity{{0x2000, 7}};
    recoverCallAbi(F, A, {{0x2000, "takes_stack_words"}}, &Image, &RegArity,
                   &TotalArity);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos[0].Args;
    ASSERT_EQ(Args.size(), 7u);
    EXPECT_EQ(Args[4].Kind, MedVar::Unspecified);
    EXPECT_EQ(Args[5].Kind, MedVar::Unspecified);
    ASSERT_TRUE(Args[6].isConst());
    EXPECT_EQ(Args[6].ConstVal, 7u);
  }
}

// Stores in the call's block that cover every outgoing slot decide what
// reaches the call, so the loop around it leaves the proof complete. One whole
// store wider than a slot is named for the caller's block scan to split.
TEST(MedABIPass, CoveredCallSetupNeedsNoPredecessor) {
  for (bool Wide : {false, true})
    for (bool IncomingSave : {false, true}) {
      SCOPED_TRACE(Wide);
      SCOPED_TRACE(IncomingSave);
      constexpr Arch A = Arch::ARM;
      const TargetRegInfo &TRI = getTargetRegInfo(A);
      const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
      MedFunc F;
      F.Entry = 0x1000;
      F.Blocks.resize(2);
      F.Blocks[0].Id = 0;
      F.Blocks[0].StartAddr = 0x1000;
      F.Blocks[0].Succs = {1};
      F.Blocks[1].Id = 1;
      F.Blocks[1].StartAddr = 0x1010;
      F.Blocks[1].Preds = {0, 1};
      F.Blocks[1].Succs = {1};
      const MedVar Low = temp(201, 1, 4, A), High = temp(202, 1, 4, A);
      // A single-word or combined r4/r5 incoming save is no outgoing argument.
      const MedVar Saved = reg(203, 0, Wide ? 8 : 4, armreg::R4, A);
      ASSERT_TRUE(TRI.isCalleeSaveReg(Saved.RegOff));
      auto &B = F.Blocks[1];
      if (Wide) {
        B.Ops.push_back(
            binary(NdOp::STORE, MedVar(), Low,
                   IncomingSave ? Saved
                                : MedVar::makeConst(0x1122334455667788ull, 8)));
      } else {
        B.Ops.push_back(binary(NdOp::STORE, MedVar(), Low,
                               IncomingSave ? Saved : MedVar::makeConst(7, 4)));
        B.Ops.push_back(binary(NdOp::STORE, MedVar(), High,
                               IncomingSave ? Saved : MedVar::makeConst(8, 4)));
      }
      B.Ops.push_back(unary(NdOp::CALL, MedVar(),
                            MedVar::makeConst(0x2000, TRI.PointerSize)));
      MedCallInfo CI;
      CI.TargetAddr = 0x2000;
      std::vector<MedVar> Found(6);
      std::vector<bool> FoundMask(6), FromStackScan(6);
      const auto Offset = [&](const MedVar &V) -> std::optional<int64_t> {
        if (V.Kind == MedVar::Temp && V.Id == Low.Id)
          return Layout.CallStackBase;
        if (V.Kind == MedVar::Temp && V.Id == High.Id)
          return Layout.CallStackBase + Layout.SlotBytes;
        return std::nullopt;
      };
      const AbiCallContext Context{F,
                                   B,
                                   static_cast<int>(B.Ops.size() - 1),
                                   CI,
                                   TRI,
                                   A,
                                   BinaryFormat::ELF,
                                   Layout,
                                   Found,
                                   FoundMask,
                                   FromStackScan,
                                   /*MaxArgs=*/2,
                                   Offset,
                                   nullptr};
      bool Incomplete = true;
      std::map<int64_t, CallSetupStackLane> WideSlots{{-1, {MedVar{}, 0}}};
      const auto Stores = callSetupStackStores(Context, nullptr, nullptr,
                                               &Incomplete, &WideSlots);
      if (IncomingSave) {
        EXPECT_TRUE(Incomplete);
        EXPECT_TRUE(Stores.empty());
        EXPECT_TRUE(WideSlots.empty());
        continue;
      }
      EXPECT_FALSE(Incomplete);
      const int64_t Base = Layout.CallStackBase;
      if (Wide) {
        EXPECT_TRUE(Stores.empty());
        ASSERT_EQ(WideSlots.size(), 2u);
        for (unsigned Lane = 0; Lane != 2; ++Lane) {
          const auto Slot = WideSlots.find(Base + Lane * Layout.SlotBytes);
          ASSERT_NE(Slot, WideSlots.end());
          ASSERT_TRUE(Slot->second.StoredValue.isConst());
          EXPECT_EQ(Slot->second.StoredValue.ConstVal, 0x1122334455667788ull);
          EXPECT_EQ(Slot->second.MemoryOffset, Lane * Layout.SlotBytes);
        }
      } else {
        EXPECT_EQ(Stores.size(), 2u);
        EXPECT_TRUE(WideSlots.empty());
      }
    }
}

TEST(MedABIPass, MIPSVariadicImportReadsSetupAcrossAJoin) {
  enum Path {
    Both,
    Replaced,
    Clobbered,
    PartialTail,
    MissingEdge,
    DuplicateEdge,
    AlternateEntry,
    Handler,
    Unbound,
    Other
  };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Path Mode : {Both, Replaced, Clobbered, PartialTail, MissingEdge,
                      DuplicateEdge, AlternateEntry, Handler, Unbound, Other}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(Mode);
      const auto &TRI = getTargetRegInfo(A);
      const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
      const auto Word = Layout.SlotBytes;
      const auto Arg = [&](int Index, int Version = 1) {
        return reg(Index, Version, Word, Layout.Registers[Index], A);
      };
      BinaryImage Image;
      Image.Arch = A;
      Image.Bits = TRI.PointerSize == 4 ? Bitness::Bits32 : Bitness::Bits64;
      Image.Format = BinaryFormat::ELF;
      Segment Slot;
      Slot.VA = 0x2000;
      Slot.Size = Slot.FileSz = TRI.PointerSize;
      Slot.Flags = SegmentFlags::Readable;
      Slot.Data.resize(TRI.PointerSize);
      Image.Segments.push_back(Slot);
      const std::string Name = Mode == Other ? "unknown_sink" : "__fprintf_chk";
      if (Mode != Unbound)
        ASSERT_TRUE(Image.recordImportStorageSlot(
            Slot.VA, Name, 0, ImportStorageEvidence::LoaderBind));

      MedFunc Func;
      Func.Entry = 0x1000;
      Func.Blocks.resize(4);
      for (int I = 0; I != 4; ++I) {
        Func.Blocks[I].Id = I;
        Func.Blocks[I].StartAddr = Func.Entry + I * 16;
        Func.Blocks[I].EndAddr = Func.Blocks[I].StartAddr + 16;
      }
      auto &Entry = Func.Blocks[0];
      auto &Join = Func.Blocks[3];
      Entry.Succs = {1, 2};
      Join.Preds = {1, 2};
      const auto Result = reg(10, 1, Word, TRI.IntReturnReg, A);
      MedOp Lookup;
      Lookup.Opcode = NdOp::CALL;
      Lookup.Output = Result;
      Lookup.Addr = Func.Entry;
      Lookup.CallSiteId = 1;
      Lookup.addInput(MedVar::makeConst(0x3000, TRI.PointerSize));
      Entry.Ops = {Lookup, unary(NdOp::COPY, Arg(2), Result)};
      // The format is prepared before the branch. The first unnamed
      // argument is selected on its two arms.
      PhiNode Tail;
      Tail.Output = Arg(3, 3);
      for (int I : {1, 2}) {
        auto &Arm = Func.Blocks[I];
        Arm.Preds = {0};
        Arm.Succs = {3};
        if (I == 2 && Mode == Replaced)
          Arm.Ops.push_back(
              unary(NdOp::COPY, Arg(2, 2), MedVar::makeConst(17, Word)));
        if (I == 2 && Mode == Clobbered) {
          MedOp Opaque;
          Opaque.Opcode = NdOp::CALL;
          Opaque.Addr = Arm.StartAddr;
          Opaque.CallSiteId = 2;
          Opaque.addInput(MedVar::makeConst(0x4000, TRI.PointerSize));
          Arm.Ops.push_back(Opaque);
        }
        if (I == 2 && Mode == PartialTail) {
          Tail.Args.emplace_back(I, MedVar::makeUnspecified(Word, A));
          continue;
        }
        Arm.Ops.push_back(
            unary(NdOp::COPY, Arg(3, I), MedVar::makeConst(I, Word)));
        Tail.Args.emplace_back(I, Arg(3, I));
      }
      if (Mode == MissingEdge)
        Tail.Args.pop_back();
      if (Mode == DuplicateEdge)
        Tail.Args.back().first = Tail.Args.front().first;
      if (Mode == AlternateEntry)
        Func.ModuleAnalysisRoots.insert(Func.Blocks[2].StartAddr);
      if (Mode == Handler)
        Func.Blocks[1].Role = MedBlockRole::HandlerResume;
      Join.Phis.push_back(Tail);
      Join.Ops = {unary(NdOp::COPY, Arg(0), MedVar::makeConst(0x5000, Word)),
                  unary(NdOp::COPY, Arg(1), MedVar::makeConst(1, Word))};
      MedOp Call;
      Call.Opcode = NdOp::INDIR_CALL;
      Call.Addr = Join.StartAddr + 8;
      Call.CallSiteId = 3;
      Call.addInput(MedVar::makeConst(Slot.VA, TRI.PointerSize,
                                      ConstantAddressProvenance::Address));
      Join.Ops.push_back(Call);
      recoverCallAbi(Func, A, {{Slot.VA, Name}}, &Image);
      ASSERT_FALSE(Func.CallInfos.empty());
      const auto &CI = Func.CallInfos.back();
      ASSERT_EQ(CI.BlockId, Join.Id);
      EXPECT_TRUE(Func.Params.empty());
      const bool Format = Mode == Both || Mode == PartialTail ||
                          Mode == MissingEdge || Mode == DuplicateEdge;
      EXPECT_EQ(CI.Args.size(), Mode == Both ? 4u : Format ? 3u : 2u);
      if (Format && CI.Args.size() >= 3) {
        EXPECT_EQ(CI.Args[2], Result);
        EXPECT_EQ(CI.VarArgFixedCount, 3);
      }
      if (Mode == Both && CI.Args.size() >= 4)
        EXPECT_EQ(CI.Args[3], Tail.Output);
    }
}

TEST(MedABIPass, ExactImportSlotsRecoverOnlyProvenIncomingRegisters) {
  for (Arch A : {Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (unsigned Mode = 0; Mode != 10; ++Mode) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(
            Mode); // Forward, mixed setup, conflict, addend, name only,
                   // conflicting directory, intervening call,
                   // predecessor, clobbering predecessor, alternate root.
        const auto &TRI = getTargetRegInfo(A);
        const auto Layout = TRI.integerArgumentLayout(Format);
        ASSERT_GE(Layout.Registers.size(), 2u);
        BinaryImage Image;
        Image.Arch = A;
        Image.Bits = TRI.PointerSize == 4 ? Bitness::Bits32 : Bitness::Bits64;
        Image.Format = Format;
        Segment Storage;
        Storage.VA = 0x2000;
        Storage.Size = Storage.FileSz = TRI.PointerSize;
        Storage.Flags = SegmentFlags::Readable;
        Storage.Data.resize(TRI.PointerSize);
        Image.Segments.push_back(Storage);
        const std::string Name =
            Format == BinaryFormat::MachO ? "_popen" : "popen";
        if (Mode != 4)
          ASSERT_TRUE(
              Image.recordImportStorageSlot(Storage.VA, Name, Mode == 3 ? 1 : 0,
                                            ImportStorageEvidence::LoaderBind));
        if (Mode == 2)
          Image.ConflictingImportStorageSlots.insert(Storage.VA);
        if (Mode == 5) {
          Import Imp;
          Imp.IATAddr = Storage.VA;
          Imp.Name = "another_import";
          Image.Imports.push_back(Imp);
        }
        MedFunc Func;
        Func.Entry = 0x1000;
        Func.Name = "forward_import";
        MedBlock B;
        B.Id = 0;
        B.StartAddr = Func.Entry;
        B.EndAddr = Func.Entry + 16;
        if (Mode == 1)
          B.Ops.push_back(unary(
              NdOp::COPY, reg(2, 1, TRI.PointerSize, Layout.Registers[1], A),
              MedVar::makeConst(7, TRI.PointerSize)));
        if (Mode == 6) {
          MedOp Opaque;
          Opaque.Opcode = NdOp::CALL;
          Opaque.addInput(MedVar::makeConst(0x3000, TRI.PointerSize));
          B.Ops.push_back(Opaque);
        }
        MedOp Call;
        Call.Opcode = NdOp::INDIR_CALL;
        Call.Addr = Func.Entry + 8;
        Call.addInput(MedVar::makeConst(Storage.VA, TRI.PointerSize,
                                        ConstantAddressProvenance::Address));
        B.Ops.push_back(Call);
        if (Mode >= 7) {
          MedBlock Entry;
          Entry.Id = 0;
          Entry.StartAddr = Func.Entry;
          Entry.EndAddr = Func.Entry + 8;
          Entry.Succs = {1};
          if (Mode == 8) {
            MedOp Opaque;
            Opaque.Opcode = NdOp::CALL;
            Opaque.addInput(MedVar::makeConst(0x3000, TRI.PointerSize));
            Entry.Ops.push_back(Opaque);
          }
          B.Id = 1;
          B.StartAddr = Func.Entry + 8;
          B.Preds = {0};
          Func.Blocks.push_back(Entry);
          if (Mode == 9)
            Func.ModuleAnalysisRoots.insert(B.StartAddr);
        }
        Func.Blocks.push_back(B);
        recoverCallAbi(Func, A, {{Storage.VA, Name}}, &Image);
        const auto &CI = Func.CallInfos.back();
        if (Mode >= 2 && Mode != 7) {
          EXPECT_TRUE(Func.Params.empty());
          EXPECT_TRUE(CI.Args.empty());
          continue;
        }
        ASSERT_EQ(CI.Args.size(), 2u);
        EXPECT_TRUE(CI.IsIndirect);
        EXPECT_EQ(CI.TargetName, Name);
        ASSERT_EQ(Func.Params.size(), Mode == 1 ? 1u : 2u);
        EXPECT_EQ(CI.Args[0].Kind, MedVar::Param);
        EXPECT_EQ(CI.Args[0].RegOff, Layout.Registers[0]);
        if (Mode == 1) {
          EXPECT_TRUE(CI.Args[1].isConst());
          EXPECT_EQ(CI.Args[1].ConstVal, 7u);
        } else {
          EXPECT_EQ(CI.Args[1].Kind, MedVar::Param);
          EXPECT_EQ(CI.Args[1].RegOff, Layout.Registers[1]);
        }
      }
}

TEST(MedABIPass, X87WaitLeavesEarlierCallSetupInPlace) {
  // FILD, FABS and FCHS first check pending x87 exceptions (X87Wait).  The
  // wait writes no register and no memory, so an argument set up before it
  // still reaches the call: an i386 push, and an x86-64 RDI.
  constexpr va_t Callee = 0x2000;
  for (Arch TheArch : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(int(TheArch));
    const bool I386 = TheArch == Arch::X86;
    const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
    const uint16_t Slot = TRI.PointerSize;
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Name = "caller";
    Func.Blocks.resize(1);
    MedBlock &Block = Func.Blocks[0];
    Block.Id = 0;
    const MedVar Argument = I386 ? temp(2, 0, Slot, TheArch)
                                 : reg(3, 1, Slot, x86reg::RDI, TheArch);
    Block.Ops.push_back(
        unary(NdOp::COPY, Argument, MedVar::makeConst(42, Slot)));
    if (I386) {
      const MedVar EntrySP = reg(1, 0, Slot, TRI.StackPointer, TheArch);
      const MedVar CallSP = reg(1, 1, Slot, TRI.StackPointer, TheArch);
      Block.Ops.push_back(
          binary(NdOp::INT_SUB, CallSP, EntrySP, MedVar::makeConst(4, Slot)));
      MedOp Push;
      Push.Opcode = NdOp::STORE;
      Push.addInput(CallSP);
      Push.addInput(Argument);
      Block.Ops.push_back(Push);
    }
    MedOp Wait;
    Wait.Opcode = NdOp::INTRINSIC;
    Wait.addInput(MedVar::makeConst(unsigned(Intrinsic::X87Wait), 2));
    Block.Ops.push_back(Wait);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = 0x1010;
    Call.addInput(MedVar::makeConst(Callee, Slot));
    Block.Ops.push_back(Call);

    const std::map<va_t, std::string> Names{{Callee, "callee"}};
    std::map<va_t, int> RegArity{{Callee, I386 ? 0 : 1}};
    std::map<va_t, int> TotalArity{{Callee, 1}};
    recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

    ASSERT_EQ(Func.CallInfos.size(), 1u);
    const auto &Args = Func.CallInfos[0].Args;
    ASSERT_EQ(Args.size(), 1u);
    EXPECT_TRUE(Args[0] == Argument ||
                (Args[0].isConst() && Args[0].ConstVal == 42))
        << int(Args[0].Kind) << ':' << Args[0].Id << ':' << Args[0].SSAVer;
  }
}

TEST(MedABIPass, AFaultingCheckLeavesEarlierCallSetupInPlace) {
  // sysctl sets RDI and RSI for fopencookie, then copies a record to the
  // stack with `movdqa`, whose alignment check (RequireAligned) only faults.
  // Neither it nor another check that only faults writes a register or
  // memory: an argument set up before it still reaches the call, an i386
  // push and an x86-64 RDI.
  constexpr va_t Callee = 0x2000;
  for (Intrinsic Check :
       {Intrinsic::RequireAligned, Intrinsic::X86RequireDivPrecondition,
        Intrinsic::Bound, Intrinsic::Into})
    for (Arch TheArch : {Arch::X86, Arch::X64}) {
      SCOPED_TRACE(unsigned(Check));
      SCOPED_TRACE(int(TheArch));
      const bool I386 = TheArch == Arch::X86;
      const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
      const uint16_t Slot = TRI.PointerSize;
      MedFunc Func;
      Func.Entry = 0x1000;
      Func.Name = "caller";
      Func.Blocks.resize(1);
      MedBlock &Block = Func.Blocks[0];
      Block.Id = 0;
      const MedVar Argument = I386 ? temp(2, 0, Slot, TheArch)
                                   : reg(3, 1, Slot, x86reg::RDI, TheArch);
      Block.Ops.push_back(
          unary(NdOp::COPY, Argument, MedVar::makeConst(42, Slot)));
      if (I386) {
        const MedVar EntrySP = reg(1, 0, Slot, TRI.StackPointer, TheArch);
        const MedVar CallSP = reg(1, 1, Slot, TRI.StackPointer, TheArch);
        Block.Ops.push_back(
            binary(NdOp::INT_SUB, CallSP, EntrySP, MedVar::makeConst(4, Slot)));
        MedOp Push;
        Push.Opcode = NdOp::STORE;
        Push.addInput(CallSP);
        Push.addInput(Argument);
        Block.Ops.push_back(Push);
      }
      MedOp Fault;
      Fault.Opcode = NdOp::INTRINSIC;
      Fault.addInput(MedVar::makeConst(unsigned(Check), 2));
      const MedVar Value = temp(5, 0, 4, TheArch);
      switch (Check) {
      case Intrinsic::RequireAligned:
        Fault.addInput(MedVar::makeConst(0x6A00, 8));
        Fault.addInput(MedVar::makeConst(16, 8));
        break;
      case Intrinsic::X86RequireDivPrecondition:
        Fault.addInput(temp(4, 0, 8, TheArch));
        Fault.addInput(Value);
        Fault.addInput(MedVar::makeConst(1, 1));
        break;
      case Intrinsic::Bound:
        Fault.addInput(Value);
        Fault.addInput(MedVar::makeConst(0x6A00, 4));
        break;
      default:
        break;
      }
      Block.Ops.push_back(Fault);
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = 0x1010;
      Call.addInput(MedVar::makeConst(Callee, Slot));
      Block.Ops.push_back(Call);

      const std::map<va_t, std::string> Names{{Callee, "callee"}};
      std::map<va_t, int> RegArity{{Callee, I386 ? 0 : 1}};
      std::map<va_t, int> TotalArity{{Callee, 1}};
      recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

      ASSERT_EQ(Func.CallInfos.size(), 1u);
      const auto &Args = Func.CallInfos[0].Args;
      ASSERT_EQ(Args.size(), 1u);
      EXPECT_TRUE(Args[0] == Argument ||
                  (Args[0].isConst() && Args[0].ConstVal == 42))
          << int(Args[0].Kind) << ':' << Args[0].Id << ':' << Args[0].SSAVer;
    }
}

TEST(MedABIPass, IntrinsicStoresInvalidateStackSetupButPreserveRegisters) {
  constexpr va_t Callee = 0x2000;
  for (Arch A : {Arch::X86, Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool SeparateBlock : {false, true})
        for (bool Store : {false, true})
          for (bool Rewrite : {false, true})
            for (bool Wide : {false, true}) {
              if (A == Arch::AArch64 && Wide)
                continue;
              SCOPED_TRACE(testing::Message()
                           << unsigned(A) << ':' << unsigned(Format) << ':'
                           << SeparateBlock << ':' << Store << ':' << Rewrite
                           << ':' << Wide);
              const auto &TRI = getTargetRegInfo(A);
              const auto Layout = TRI.integerArgumentLayout(Format);
              const auto Word = TRI.PointerSize;
              const int Registers =
                  A == Arch::X86 ? 0 : Layout.Registers.size();
              MedFunc F;
              F.Entry = 0x1000;
              F.Blocks.resize(SeparateBlock ? 2 : 1);
              auto &Entry = F.Blocks.front();
              auto &Exit = F.Blocks.back();
              Entry.Id = 0;
              Entry.StartAddr = F.Entry;
              if (SeparateBlock) {
                Exit.Id = 17;
                Exit.StartAddr = F.Entry + 16;
                Entry.Succs = {17};
                Exit.Preds = {0};
              }
              const auto SP = reg(1, 0, Word, TRI.StackPointer, A);
              addLiveIn(Entry, SP);
              const auto CallSP = reg(1, 1, Word, TRI.StackPointer, A);
              Entry.Ops.push_back(binary(NdOp::INT_SUB, CallSP, SP,
                                         MedVar::makeConst(64, Word)));
              const auto Address = temp(2, 0, Word, A);
              Entry.Ops.push_back(
                  binary(NdOp::INT_ADD, Address, CallSP,
                         MedVar::makeConst(Layout.CallStackBase, Word)));
              for (int I = 0; I < Registers; ++I)
                Entry.Ops.push_back(unary(
                    NdOp::COPY, reg(10 + I, 1, Word, Layout.Registers[I], A),
                    MedVar::makeConst(100 + I, Word)));
              const auto Write =
                  binary(NdOp::STORE, {}, Address, MedVar::makeConst(42, Word));
              Entry.Ops.push_back(Write);
              MedOp Memory;
              Memory.Opcode = NdOp::INTRINSIC;
              if (A == Arch::AArch64) {
                // str/ldr x0,[x1],#8, represented as one memory operation.
                Memory.Output = temp(30, 0, Store ? 8 : 16, A);
                Memory.addInput(MedVar::makeConst(
                    unsigned(Store ? Intrinsic::A64_StoreWriteback
                                   : Intrinsic::A64_LoadWriteback),
                    2));
                Memory.addInput(Address);
                Memory.addInput(
                    MedVar::makeConst(Store ? 0xf8008420 : 0xf8408420, 4));
                if (Store)
                  Memory.addInput(MedVar::makeConst(0, 8));
                ASSERT_TRUE(aarch64WritebackMemoryMedShapeIsValid(Memory));
              } else {
                // VCVTPS2PH writes 8/16 bytes; VCVTPH2PS only reads them.
                auto EffectiveAddress = Address;
                if (A == Arch::X86) {
                  EffectiveAddress = temp(31, 0, 8, A);
                  Exit.Ops.push_back(
                      unary(NdOp::INT_ZEXT, EffectiveAddress, Address));
                }
                Memory.Output = temp(30, 0, Store ? 4 : (Wide ? 36 : 20), A);
                Memory.addInput(MedVar::makeConst(
                    unsigned(Store ? Intrinsic::X86F16CStoreState
                                   : Intrinsic::X86F16CReadState),
                    2));
                Memory.addInput(EffectiveAddress);
                if (Store)
                  Memory.addInput(MedVar::makeConst(0, Wide ? 32 : 16));
                Memory.addInput(MedVar::makeConst((Wide ? 2 : 0) | Store, 1));
                Memory.addInput(MedVar::makeConst(0, 1));
                Memory.addInput(MedVar::makeConst(0x1f80, 4));
                ASSERT_TRUE(x86FPStateShapeIsValid(
                    static_cast<Intrinsic>(Memory.Inputs[0].ConstVal),
                    x86FPStateMedShape(Memory)));
              }
              EXPECT_EQ(endsCallArgumentSetup(Memory), Store);
              EXPECT_FALSE(endsCallArgumentSetup(Memory, true));
              auto Malformed = Memory;
              Malformed.MemoryOrdering = NdMemoryOrdering::Acquire;
              EXPECT_TRUE(endsCallArgumentSetup(Malformed));
              EXPECT_TRUE(endsCallArgumentSetup(Malformed, true));
              Exit.Ops.push_back(Memory);
              if (Rewrite)
                Exit.Ops.push_back(Write);
              MedOp Call;
              Call.Opcode = NdOp::CALL;
              Call.addInput(MedVar::makeConst(Callee, Word));
              Exit.Ops.push_back(Call);
              BinaryImage Image;
              Image.Arch = A;
              Image.Format = Format;
              std::map<va_t, int> RegArity{{Callee, Registers}};
              std::map<va_t, int> TotalArity{{Callee, Registers + 1}};
              recoverCallAbi(F, A, {{Callee, "callee"}}, &Image, &RegArity,
                             &TotalArity);
              ASSERT_EQ(F.CallInfos.size(), 1u);
              const auto &Args = F.CallInfos.front().Args;
              ASSERT_EQ(Args.size(), size_t(Registers + 1));
              for (int I = 0; I < Registers; ++I)
                EXPECT_EQ(Args[I], MedVar::makeConst(100 + I, Word));
              if (Store && !Rewrite)
                EXPECT_EQ(Args.back().Kind, MedVar::Unspecified);
              else
                EXPECT_EQ(Args.back(), MedVar::makeConst(42, Word));
            }
}

TEST(MedABIPass, I386TailJumpPassesItsIncomingStackSlots) {
  // `jmp callee` leaves on this function's entry stack: the callee reads its
  // arguments at 4(%esp) and 8(%esp), above the return address.  swapper
  // rewrites both slots; addone rewrites the first and passes the second
  // through, which makes it a parameter of addone as well.
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  for (bool Swap : {true, false}) {
    SCOPED_TRACE(Swap);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Name = Swap ? "swapper" : "addone";
    Func.Blocks.resize(1);
    MedBlock &Block = Func.Blocks[0];
    Block.Id = 0;
    const MedVar EntrySP = reg(1, 0, 4, TRI.StackPointer, TheArch);
    const MedVar Low = temp(2, 0, 4, TheArch), High = temp(3, 0, 4, TheArch);
    Block.Ops.push_back(
        binary(NdOp::INT_ADD, Low, EntrySP, MedVar::makeConst(4, 4)));
    Block.Ops.push_back(
        binary(NdOp::INT_ADD, High, EntrySP, MedVar::makeConst(8, 4)));
    const MedVar A = temp(4, 0, 4, TheArch), B = temp(5, 0, 4, TheArch);
    MedOp LoadA = unary(NdOp::LOAD, A, Low);
    Block.Ops.push_back(LoadA);
    auto Store = [&](const MedVar &Address, const MedVar &Value) {
      MedOp Op;
      Op.Opcode = NdOp::STORE;
      Op.addInput(Address);
      Op.addInput(Value);
      Block.Ops.push_back(Op);
    };
    if (Swap) {
      Block.Ops.push_back(unary(NdOp::LOAD, B, High));
      Store(Low, B);
      Store(High, A);
    } else {
      Block.Ops.push_back(binary(NdOp::INT_ADD, B, A, MedVar::makeConst(1, 4)));
      Store(Low, B);
    }
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = 0x1010;
    Call.Output = reg(6, 1, 4, TRI.IntReturnReg, TheArch);
    Call.addInput(MedVar::makeConst(Callee, 4));
    Block.Ops.push_back(Call);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = 0x1010;
    Return.addInput(Call.Output);
    Block.Ops.push_back(Return);

    const std::map<va_t, std::string> Names{{Callee, "callee"}};
    std::map<va_t, int> RegArity{{Callee, 0}};
    std::map<va_t, int> TotalArity{{Callee, 2}};
    recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

    ASSERT_EQ(Func.CallInfos.size(), 1u);
    const auto &Args = Func.CallInfos[0].Args;
    ASSERT_EQ(Args.size(), 2u);
    if (Swap) {
      EXPECT_EQ(Args[0], B);
      EXPECT_EQ(Args[1], A);
    } else {
      EXPECT_EQ(Args[0], B);
      EXPECT_EQ(Args[1].Kind, MedVar::Param);
      EXPECT_EQ(Args[1].Id, 1);
      EXPECT_TRUE(std::any_of(Func.Params.begin(), Func.Params.end(),
                              [](const MedVar &P) {
                                return P.Kind == MedVar::Param && P.Id == 1 &&
                                       P.RegOff == kNoParamReg;
                              }));
    }
  }
}

TEST(HighCallArguments, X87WaitLeavesEarlierCallSetupInPlace) {
  // As in MedABIPass: an argument set up before the wait for pending x87
  // exceptions that FILD, FABS and FCHS make still reaches the call.
  constexpr va_t Callee = 0x2000;
  for (Arch TheArch : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(int(TheArch));
    const bool I386 = TheArch == Arch::X86;
    const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
    const uint16_t Slot = TRI.PointerSize;
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Name = "caller";
    Func.Blocks.resize(1);
    MedBlock &Block = Func.Blocks[0];
    Block.Id = 0;
    const MedVar EntrySP = reg(1, 0, Slot, TRI.StackPointer, TheArch);
    addLiveIn(Block, EntrySP);
    if (I386) {
      const MedVar CallSP = reg(1, 1, Slot, TRI.StackPointer, TheArch);
      Block.Ops.push_back(
          binary(NdOp::INT_SUB, CallSP, EntrySP, MedVar::makeConst(4, Slot)));
      MedOp Push;
      Push.Opcode = NdOp::STORE;
      Push.addInput(CallSP);
      Push.addInput(MedVar::makeConst(42, Slot));
      Block.Ops.push_back(Push);
    } else {
      Block.Ops.push_back(unary(NdOp::COPY,
                                reg(2, 1, Slot, x86reg::RDI, TheArch),
                                MedVar::makeConst(42, Slot)));
    }
    MedOp Wait;
    Wait.Opcode = NdOp::INTRINSIC;
    Wait.addInput(MedVar::makeConst(unsigned(Intrinsic::X87Wait), 2));
    Block.Ops.push_back(Wait);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = 0x1010;
    Call.addInput(MedVar::makeConst(Callee, Slot));
    // A summarized x86-64 callee takes its register arguments as the call's
    // inputs (LowToMed); the scan collects them only without a summary.
    if (I386)
      Call.CalleeStackArgs = 1;
    Block.Ops.push_back(Call);

    MedToHighConverter Converter;
    HighFunc High = Converter.convert(Func, TheArch);
    const HighExpr *CallExpr = nullptr;
    walkStmts(High.Body, [&](const HighStmt &Stmt) {
      if (Stmt.Kind == StmtKind::Call && Stmt.CallExpr)
        CallExpr = Stmt.CallExpr.get();
    });
    ASSERT_NE(CallExpr, nullptr);
    ASSERT_EQ(CallExpr->Operands.size(), 1u);
    ASSERT_EQ(CallExpr->Operands[0]->Kind, ExprKind::Const);
    EXPECT_EQ(CallExpr->Operands[0]->ConstVal, 42u);
  }
}

TEST(HighCallArguments, AArch64FullRegisterBankExtendsStackStoreScan) {
  constexpr Arch TheArch = Arch::AArch64;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "long_call_setup";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const MedVar EntrySP = reg(1, 0, TRI.PointerSize, TRI.StackPointer, TheArch);
  addLiveIn(Block, EntrySP);

  MedOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(EntrySP);
  Store.addInput(MedVar::makeConst(0x9000, TRI.PointerSize));
  Block.Ops.push_back(Store);

  // Keep the outgoing stack store farther from the generic local scan window.
  // AArch64 constant materialization can need several MedIR operations for
  // each of x0-x7 before the call, but a complete register bank proves that a
  // following [sp] slot is ABI-plausible as argument 8.
  for (int I = 0; I < 5; ++I)
    Block.Ops.push_back(unary(NdOp::COPY,
                              temp(10 + I, 0, TRI.PointerSize, TheArch),
                              MedVar::makeConst(0x100 + I, TRI.PointerSize)));
  for (int I = 0; I < 8; ++I)
    Block.Ops.push_back(
        unary(NdOp::COPY,
              reg(20 + I, 0, TRI.PointerSize, TRI.IntParamRegs[I], TheArch),
              MedVar::makeConst(I + 1, TRI.PointerSize)));

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1100;
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  Block.Ops.push_back(Call);

  MedToHighConverter Converter;
  HighFunc High = Converter.convert(Func, TheArch);
  auto HighCall = std::find_if(
      High.Body.begin(), High.Body.end(),
      [](const HighStmt &Stmt) { return Stmt.Kind == StmtKind::Call; });
  ASSERT_NE(HighCall, High.Body.end());
  ASSERT_TRUE(HighCall->CallExpr);
  ASSERT_EQ(HighCall->CallExpr->Operands.size(), 9u);
  ASSERT_EQ(HighCall->CallExpr->Operands.back()->Kind, ExprKind::Const);
  EXPECT_EQ(HighCall->CallExpr->Operands.back()->ConstVal, 0x9000u);
}

TEST(MedABIPass, Win64UnknownCalleeRecoversUnwrittenLiveInRcx) {
  constexpr va_t Callee = 0x140002000;
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  const MedVar RCX0 = reg(10, 0, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX0 = reg(11, 0, 8, x86reg::RDX, Arch::X64);
  const MedVar RBX0 = reg(20, 0, 8, x86reg::RBX, Arch::X64);
  const MedVar RDI0 = reg(23, 0, 8, x86reg::RDI, Arch::X64);
  const MedVar RDI1 = reg(23, 1, 8, x86reg::RDI, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 8, x86reg::RDX, Arch::X64);
  const MedVar RSP0 = reg(4, 0, 8, x86reg::RSP, Arch::X64);
  const MedVar RSP1 = reg(4, 1, 8, x86reg::RSP, Arch::X64);
  const MedVar RSP2 = reg(4, 2, 8, x86reg::RSP, Arch::X64);
  const MedVar Home8 = temp(50, 1, 8, Arch::X64);
  const MedVar Home10 = temp(51, 3, 8, Arch::X64);
  const MedVar Lea = temp(52, 6, 8, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "CRecord_GetRecordNameWithColor";
  Func.CC = CallingConv::Win64;
  Func.Blocks.resize(1);
  Func.Blocks[0].Id = 0;
  addLiveIn(Func.Blocks[0], RSP0);
  addLiveIn(Func.Blocks[0], RBX0);
  addLiveIn(Func.Blocks[0], RDX0);
  addLiveIn(Func.Blocks[0], RDI0);
  addLiveIn(Func.Blocks[0], RCX0);

  MedOp AddHome8 = binary(NdOp::INT_ADD, Home8, RSP0, MedVar::makeConst(8, 8));
  Func.Blocks[0].Ops.push_back(AddHome8);
  MedOp StoreRbx;
  StoreRbx.Opcode = NdOp::STORE;
  StoreRbx.addInput(Home8);
  StoreRbx.addInput(RBX0);
  Func.Blocks[0].Ops.push_back(StoreRbx);
  MedOp AddHome10 =
      binary(NdOp::INT_ADD, Home10, RSP0, MedVar::makeConst(0x10, 8));
  Func.Blocks[0].Ops.push_back(AddHome10);
  MedOp StoreRdx;
  StoreRdx.Opcode = NdOp::STORE;
  StoreRdx.addInput(Home10);
  StoreRdx.addInput(RDX0);
  Func.Blocks[0].Ops.push_back(StoreRdx);
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_SUB, RSP1, RSP0, MedVar::makeConst(8, 8)));
  MedOp StoreRdi;
  StoreRdi.Opcode = NdOp::STORE;
  StoreRdi.addInput(RSP1);
  StoreRdi.addInput(RDI0);
  Func.Blocks[0].Ops.push_back(StoreRdi);
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_SUB, RSP2, RSP1, MedVar::makeConst(0x20, 8)));
  Func.Blocks[0].Ops.push_back(unary(NdOp::COPY, RDI1, RDX0));
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_ADD, Lea, RSP2, MedVar::makeConst(0x38, 8)));
  Func.Blocks[0].Ops.push_back(unary(NdOp::COPY, RDX1, Lea));

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = reg(1, 0, 8, TRI.IntReturnReg, Arch::X64);
  Call.addInput(MedVar::makeConst(Callee, 8));
  Func.Blocks[0].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{{Callee, "CRecord_GetRecordName"}};
  recoverCallAbi(Func, Arch::X64, Names, &Img);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 2u) << Func.CallInfos[0].Args.size();
  EXPECT_EQ(Func.CallInfos[0].Args[0].RegOff, x86reg::RCX);
  EXPECT_EQ(Func.CallInfos[0].Args[1], Lea);

  llvm::LLVMContext Ctx;
  auto Module = MedLLVMEmitter().emit({Func}, Ctx, Func.Name, Arch::X64, {},
                                      &Img, BinaryFormat::COFF);
  ASSERT_NE(Module, nullptr);
  unsigned TwoArgCalls = 0;
  for (const llvm::Function &Fn : *Module)
    for (const llvm::BasicBlock &BB : Fn)
      for (const llvm::Instruction &Inst : BB)
        if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst))
          if (Call->arg_size() == 2)
            ++TwoArgCalls;
  EXPECT_EQ(TwoArgCalls, 1u);
}

TEST(MedABIPass, TheRegisterATargetIsLoadedThroughProvesNoArgument) {
  // An indirect call whose arity nothing gives passes the registers its
  // setup writes, and a written one establishes the untouched incoming ones
  // below it.  The register the target itself is loaded through is no such
  // setup: the call needs the address there whatever it passes.
  // `sqlite3_free` loads its configuration's address into RDX and jumps
  // through a slot of it (`mov rdx, [config]; jmp [rdx+0x28]`).  RDX read as
  // a third argument made RSI, which the function never touches, a second,
  // and so a parameter each of its callers passed an unknown value for.
  // Where the function sets RSI itself the call passes all three as before.
  //   test rdi, rdi; je out; [mov esi, 7;] mov rdx, [slot]; jmp [rdx+0x28]
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  const MedVar RDI0 = reg(10, 0, 8, x86reg::RDI, Arch::X64);
  const MedVar RSI1 = reg(12, 1, 8, x86reg::RSI, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 8, x86reg::RDX, Arch::X64);
  const MedVar Zero = temp(49, 1, 1, Arch::X64);
  const MedVar Base = temp(50, 1, 8, Arch::X64);
  const MedVar Slot = temp(51, 1, 8, Arch::X64);
  const MedVar Fn = temp(52, 1, 8, Arch::X64);
  for (const bool Tail : {true, false})
    for (const bool SetsSecond : {false, true}) {
      SCOPED_TRACE(testing::Message()
                   << "tail=" << Tail << " sets-second=" << SetsSecond);
      MedFunc Func;
      Func.Entry = 0x1000;
      Func.Name = "release";
      MedVar P;
      P.Kind = MedVar::Param;
      P.TheArch = Arch::X64;
      P.Id = 10;
      P.Size = 8;
      P.RegOff = x86reg::RDI;
      Func.Params.push_back(P);
      Func.Blocks.resize(3);
      Func.Blocks[0].Id = 0;
      Func.Blocks[0].Succs = {1, 2};
      addLiveIn(Func.Blocks[0], RDI0);
      Func.Blocks[0].Ops.push_back(
          binary(NdOp::INT_EQUAL, Zero, RDI0, MedVar::makeConst(0, 8)));
      MedOp Branch;
      Branch.Opcode = NdOp::COND_BR;
      Branch.addInput(MedVar::makeConst(0x1020, 8));
      Branch.addInput(Zero);
      Func.Blocks[0].Ops.push_back(Branch);
      Func.Blocks[1].Id = 1;
      Func.Blocks[1].Preds = {0};
      if (SetsSecond)
        Func.Blocks[1].Ops.push_back(
            unary(NdOp::COPY, RSI1, MedVar::makeConst(7, 8)));
      Func.Blocks[1].Ops.push_back(
          unary(NdOp::LOAD, Base, MedVar::makeConst(0x4000, 8)));
      Func.Blocks[1].Ops.push_back(unary(NdOp::COPY, RDX1, Base));
      Func.Blocks[1].Ops.push_back(
          binary(NdOp::INT_ADD, Slot, Base, MedVar::makeConst(0x28, 8)));
      Func.Blocks[1].Ops.push_back(unary(NdOp::LOAD, Fn, Slot));
      MedOp Call;
      Call.Opcode = NdOp::INDIR_CALL;
      Call.Addr = 0x1010;
      Call.Output = reg(1, 1, 8, TRI.IntReturnReg, Arch::X64);
      Call.addInput(Fn);
      Func.Blocks[1].Ops.push_back(Call);
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Tail ? 0x1010 : 0x1013;
      Func.Blocks[1].Ops.push_back(Return);
      Func.Blocks[2].Id = 2;
      Func.Blocks[2].Preds = {0};
      Func.Blocks[2].StartAddr = 0x1020;
      MedOp Out;
      Out.Opcode = NdOp::RETURN;
      Out.Addr = 0x1020;
      Func.Blocks[2].Ops.push_back(Out);

      BinaryImage Img;
      Img.Arch = Arch::X64;
      Img.Bits = Bitness::Bits64;
      Img.Format = BinaryFormat::ELF;
      recoverCallAbi(Func, Arch::X64, {}, &Img);
      EXPECT_EQ(Func.Params.size(), 1u);
      ASSERT_EQ(Func.CallInfos.size(), 1u);
      const std::vector<MedVar> &Arguments = Func.CallInfos[0].Args;
      ASSERT_EQ(Arguments.size(), SetsSecond ? 3u : 1u);
      EXPECT_EQ(Arguments[0].RegOff, x86reg::RDI);
      if (SetsSecond) {
        EXPECT_TRUE(Arguments[1].isConst() && Arguments[1].ConstVal == 7);
        EXPECT_EQ(Arguments[2], Base);
      }
    }
}

TEST(MedABIPass, Win64VTableIndirectRecoversThisAndSret) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  const MedVar RCX0 = reg(10, 0, 8, x86reg::RCX, Arch::X64);
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX0 = reg(11, 0, 8, x86reg::RDX, Arch::X64);
  const MedVar Add32 = temp(50, 1, 8, Arch::X64);
  const MedVar Badge = temp(51, 1, 8, Arch::X64);
  const MedVar Vtbl = temp(52, 1, 8, Arch::X64);
  const MedVar Slot = temp(53, 1, 8, Arch::X64);
  const MedVar Fn = temp(54, 1, 8, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140016d30;
  Func.Name = "CRecordBadge_GetDisplayName";
  Func.CC = CallingConv::Win64;
  for (int I = 0; I < 2; ++I) {
    MedVar P;
    P.Kind = MedVar::Param;
    P.TheArch = Arch::X64;
    P.Id = I;
    P.Size = 8;
    P.RegOff = I == 0 ? x86reg::RCX : x86reg::RDX;
    Func.Params.push_back(P);
  }
  Func.Blocks.resize(2);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1};
  addLiveIn(Func.Blocks[0], RCX0);
  addLiveIn(Func.Blocks[0], RDX0);
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_ADD, Add32, RCX0, MedVar::makeConst(32, 8)));
  Func.Blocks[0].Ops.push_back(unary(NdOp::LOAD, Badge, Add32));
  Func.Blocks[0].Ops.push_back(unary(NdOp::COPY, RCX1, Badge));
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  Func.Blocks[1].Ops.push_back(unary(NdOp::LOAD, Vtbl, RCX1));
  Func.Blocks[1].Ops.push_back(
      binary(NdOp::INT_ADD, Slot, Vtbl, MedVar::makeConst(88, 8)));
  Func.Blocks[1].Ops.push_back(unary(NdOp::LOAD, Fn, Slot));
  MedOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.Output = reg(1, 0, 8, TRI.IntReturnReg, Arch::X64);
  Call.addInput(Fn);
  Func.Blocks[1].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  recoverCallAbi(Func, Arch::X64, {}, &Img);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 2u) << Func.CallInfos[0].Args.size();
  // Recovery keeps the value copied into RCX, before the redundant register
  // copy. The vtable shape must preserve that already-proven object argument;
  // replacing it with the register alias is unnecessary and would also allow
  // C callback tables to replace a different explicit first argument.
  EXPECT_EQ(Func.CallInfos[0].Args[0], Badge);
  EXPECT_EQ(Func.CallInfos[0].Args[1].RegOff, x86reg::RDX);

  llvm::LLVMContext Ctx;
  auto Module = MedLLVMEmitter().emit({Func}, Ctx, Func.Name, Arch::X64, {},
                                      &Img, BinaryFormat::COFF);
  ASSERT_NE(Module, nullptr);
  unsigned TwoArgCalls = 0;
  for (const llvm::Function &FnIR : *Module)
    for (const llvm::BasicBlock &BB : FnIR)
      for (const llvm::Instruction &Inst : BB)
        if (const auto *CI = llvm::dyn_cast<llvm::CallInst>(&Inst))
          if (!CI->getCalledFunction() && CI->arg_size() == 2)
            ++TwoArgCalls;
  EXPECT_EQ(TwoArgCalls, 1u);
}

TEST(MedABIPass, ARMMixedVariadicStoresNeedTheSameCompleteOutgoingSlot) {
  constexpr Arch A = Arch::ARM;
  const auto &TRI = getTargetRegInfo(A);
  const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
  MedFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    F.Blocks[I].Id = I;
    F.Blocks[I].StartAddr = F.Entry + 16 * I;
    F.Blocks[I].EndAddr = F.Blocks[I].StartAddr + 16;
  }
  auto &Call = F.Blocks.back();
  Call.Preds = {1, 2};
  F.Blocks.front().Succs = {1, 2};
  for (int I : {1, 2}) {
    F.Blocks[I].Preds = {0};
    F.Blocks[I].Succs = {3};
  }
  auto &Wide = F.Blocks[1].Ops;
  auto &Pair = F.Blocks[2].Ops;
  const MedVar SP = reg(11, 1, 4, TRI.StackPointer, A);
  const MedVar High = temp(12, 1, 4, A);
  Wide.push_back(binary(NdOp::STORE, {}, SP, temp(3, 1, 8, A)));
  Pair.push_back(binary(NdOp::STORE, {}, SP, temp(4, 1, 4, A)));
  Pair.push_back(binary(NdOp::STORE, {}, High, temp(5, 1, 4, A)));
  Call.Ops.push_back(unary(NdOp::CALL, {}, MedVar::makeConst(0x2000, 4)));
  MedCallInfo CI;
  const MedBlockIdIndex Blocks(F);
  std::vector<MedVar> Found(6);
  std::vector<bool> FoundMask(6), FromStackScan(6);
  const auto Offset = [&](const MedVar &V) -> std::optional<int64_t> {
    if (V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer)
      return 0;
    if (V == High)
      return 4;
    return std::nullopt;
  };
  const AbiCallContext Context{F,
                               Call,
                               0,
                               CI,
                               TRI,
                               A,
                               BinaryFormat::ELF,
                               Layout,
                               Found,
                               FoundMask,
                               FromStackScan,
                               6,
                               Offset,
                               &Blocks};
  EXPECT_EQ(armJoinedVariadicDoubleword(Context), SP);
  Call.ExceptionalPreds.emplace_back();
  EXPECT_FALSE(armJoinedVariadicDoubleword(Context));
  Call.ExceptionalPreds.clear();
  ++Pair[0].Inputs[0].SSAVer;
  EXPECT_FALSE(armJoinedVariadicDoubleword(Context));
  --Pair[0].Inputs[0].SSAVer;
  Pair.push_back(Call.Ops.front());
  EXPECT_FALSE(armJoinedVariadicDoubleword(Context));
  Pair.pop_back();
  Pair.pop_back();
  EXPECT_FALSE(armJoinedVariadicDoubleword(Context));
}

TEST(MedABIPass, ARMIndirectArgumentNeedsSetupOnEveryPath) {
  for (bool Clobbered : {false, true})
    for (bool Declared : {false, true}) {
      const auto &TRI = getTargetRegInfo(Arch::ARM);
      const auto Registers = TRI.integerParamRegs(BinaryFormat::COFF);
      const auto Word = [&](int Slot, int Version) {
        return reg(10 + Slot, Version, 4, Registers[Slot], Arch::ARM);
      };
      MedFunc F;
      F.Entry = 0x401000;
      F.Blocks.resize(4);
      for (int I = 0; I < 4; ++I) {
        F.Blocks[I].Id = I;
        F.Blocks[I].StartAddr = F.Entry + I * 16;
        F.Blocks[I].EndAddr = F.Blocks[I].StartAddr + 16;
      }
      F.Blocks[0].Succs = {1, 2};
      for (int I : {1, 2}) {
        F.Blocks[I].Preds = {0};
        F.Blocks[I].Succs = {3};
        if (Clobbered && I == 1) {
          MedOp Prior;
          Prior.Opcode = NdOp::CALL;
          Prior.CallSiteId = 1;
          Prior.addInput(MedVar::makeConst(0x402000, 4));
          F.Blocks[I].Ops.push_back(Prior);
          auto &Left = F.CallClobbers.emplace_back();
          Left.Value = Word(1, I);
          Left.CallSiteId = Prior.CallSiteId;
        } else {
          F.Blocks[I].Ops.push_back(
              unary(NdOp::COPY, Word(1, I), MedVar::makeConst(I, 4)));
        }
      }
      auto &Join = F.Blocks.back();
      Join.Preds = {1, 2};
      Join.Phis.push_back({Word(1, 3), {{1, Word(1, 1)}, {2, Word(1, 2)}}});
      Join.Ops.push_back(
          unary(NdOp::COPY, Word(0, 1), MedVar::makeConst(7, 4)));
      Join.Ops.push_back(
          unary(NdOp::COPY, Word(2, 1), MedVar::makeConst(8, 4)));
      MedOp Call;
      Call.Opcode = NdOp::INDIR_CALL;
      Call.CallSiteId = 2;
      Call.addInput(Word(3, 1));
      if (Declared) {
        Call.CalleeRegisterArgs = 3;
        Call.addInput(Word(0, 1));
        Call.addInput(Word(1, 3));
        Call.addInput(Word(2, 1));
      }
      Join.Ops.push_back(Call);
      BinaryImage Image;
      Image.Arch = Arch::ARM;
      Image.Bits = Bitness::Bits32;
      Image.Format = BinaryFormat::COFF;
      recoverCallAbi(F, Arch::ARM, {}, &Image);
      ASSERT_FALSE(F.CallInfos.empty());
      const auto &Args = F.CallInfos.back().Args;
      EXPECT_EQ(Args.size(), Clobbered && !Declared ? 1u : 3u)
          << Clobbered << " " << Declared;
    }
}

TEST(MedABIPass, Win64InBlockConstantOverridesJoinPhi) {
  constexpr va_t Callee = 0x140002000;
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 8, x86reg::RDX, Arch::X64);
  const MedVar R81 = reg(12, 1, 4, x86reg::R8, Arch::X64);
  const MedVar R9Then = reg(13, 1, 4, x86reg::R9, Arch::X64);
  const MedVar R9Else = reg(13, 2, 4, x86reg::R9, Arch::X64);
  const MedVar R9Join = reg(13, 3, 4, x86reg::R9, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "find_nkey_join";
  Func.CC = CallingConv::Win64;
  Func.Blocks.resize(4);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1, 2};
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  Func.Blocks[1].Succs = {3};
  Func.Blocks[1].Ops.push_back(
      unary(NdOp::COPY, R9Then, MedVar::makeConst(42, 4)));
  Func.Blocks[2].Id = 2;
  Func.Blocks[2].Preds = {0};
  Func.Blocks[2].Succs = {3};
  Func.Blocks[2].Ops.push_back(
      unary(NdOp::COPY, R9Else, MedVar::makeConst(0, 4)));
  Func.Blocks[3].Id = 3;
  Func.Blocks[3].Preds = {1, 2};
  Func.Blocks[3].Phis.push_back({R9Join, {{1, R9Then}, {2, R9Else}}});
  Func.Blocks[3].Ops.push_back(unary(NdOp::COPY,
                                     reg(13, 4, 4, x86reg::R9, Arch::X64),
                                     MedVar::makeConst(0, 4)));
  Func.Blocks[3].Ops.push_back(unary(NdOp::COPY, R81, MedVar::makeConst(1, 4)));
  Func.Blocks[3].Ops.push_back(
      unary(NdOp::COPY, RDX1, MedVar::makeConst(0x140005000, 8)));
  Func.Blocks[3].Ops.push_back(
      unary(NdOp::COPY, RCX1, MedVar::makeConst(0x140006000, 8)));
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(Callee, 8));
  Func.Blocks[3].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{{Callee, "Catalog_Lookup"}};
  recoverCallAbi(Func, Arch::X64, Names, &Img);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 4u) << Func.CallInfos[0].Args.size();
  EXPECT_TRUE(Func.CallInfos[0].Args[3].isConst());
  EXPECT_EQ(Func.CallInfos[0].Args[3].ConstVal, 0u);
}

TEST(MedABIPass, Win64JoinPhiFlowsThroughInBlockCopy) {
  constexpr va_t Callee = 0x140002000;
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 8, x86reg::RDX, Arch::X64);
  const MedVar R81 = reg(12, 1, 4, x86reg::R8, Arch::X64);
  const MedVar R9Then = reg(13, 1, 4, x86reg::R9, Arch::X64);
  const MedVar R9Else = reg(13, 2, 4, x86reg::R9, Arch::X64);
  const MedVar R9Join = reg(13, 3, 4, x86reg::R9, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "find_nkey_join_incoming";
  Func.CC = CallingConv::Win64;
  Func.Blocks.resize(4);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1, 2};
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  Func.Blocks[1].Succs = {3};
  Func.Blocks[1].Ops.push_back(
      unary(NdOp::COPY, R9Then, MedVar::makeConst(42, 4)));
  Func.Blocks[2].Id = 2;
  Func.Blocks[2].Preds = {0};
  Func.Blocks[2].Succs = {3};
  Func.Blocks[2].Ops.push_back(
      unary(NdOp::COPY, R9Else, MedVar::makeConst(0, 4)));
  Func.Blocks[3].Id = 3;
  Func.Blocks[3].Preds = {1, 2};
  Func.Blocks[3].Phis.push_back({R9Join, {{1, R9Then}, {2, R9Else}}});
  Func.Blocks[3].Ops.push_back(
      unary(NdOp::COPY, reg(13, 4, 4, x86reg::R9, Arch::X64), R9Join));
  Func.Blocks[3].Ops.push_back(unary(NdOp::COPY, R81, MedVar::makeConst(1, 4)));
  Func.Blocks[3].Ops.push_back(
      unary(NdOp::COPY, RDX1, MedVar::makeConst(0x140005000, 8)));
  Func.Blocks[3].Ops.push_back(
      unary(NdOp::COPY, RCX1, MedVar::makeConst(0x140006000, 8)));
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(Callee, 8));
  Func.Blocks[3].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{{Callee, "Catalog_Lookup"}};
  recoverCallAbi(Func, Arch::X64, Names, &Img);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 4u) << Func.CallInfos[0].Args.size();
  EXPECT_EQ(Func.CallInfos[0].Args[3].Id, R9Join.Id);
  EXPECT_EQ(Func.CallInfos[0].Args[3].SSAVer, R9Join.SSAVer);
}

TEST(MedABIPass, Win64CallOnlyBlockRecoversPredSetupR8) {
  constexpr va_t Callee = 0x140002000;
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 8, x86reg::RDX, Arch::X64);
  const MedVar R81 = reg(12, 1, 8, x86reg::R8, Arch::X64);
  const MedVar RBP1 = reg(20, 1, 8, x86reg::RBP, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "getrecordname_custom";
  Func.CC = CallingConv::Win64;
  for (int I = 0; I < 2; ++I) {
    MedVar P;
    P.Kind = MedVar::Param;
    P.TheArch = Arch::X64;
    P.Id = I;
    P.Size = 8;
    P.RegOff = I == 0 ? x86reg::RCX : x86reg::RDX;
    Func.Params.push_back(P);
  }
  Func.Blocks.resize(2);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1};
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RCX1, MedVar::makeConst(0x140005000, 8)));
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RDX1, MedVar::makeConst(0x140006000, 8)));
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_ADD, R81, RBP1, MedVar::makeConst(0x40, 8)));
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(Callee, 8));
  Func.Blocks[1].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{{Callee, "GetCustomRecordName"}};
  recoverCallAbi(Func, Arch::X64, Names, &Img);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 3u) << Func.CallInfos[0].Args.size();
  EXPECT_EQ(Func.CallInfos[0].Args[2].Id, R81.Id);
  EXPECT_EQ(Func.CallInfos[0].Args[2].SSAVer, R81.SSAVer);
}

TEST(MedABIPass, Win64InterveningThiscallKeepsPredNonNullGuardAsThis) {
  constexpr va_t GetCatalog = 0x140003350;
  constexpr va_t GetPeriod = 0x14000361B;
  const MedVar RCX0 = reg(10, 0, 8, x86reg::RCX, Arch::X64);
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RAX1 = reg(1, 1, 4, x86reg::RAX, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 4, x86reg::RDX, Arch::X64);
  const MedVar Table = temp(76, 1, 8, Arch::X64);
  const MedVar Cmp = temp(77, 1, 1, Arch::X64);
  const MedVar Record = temp(80, 1, 8, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "CRecord_GetRecordName";
  Func.CC = CallingConv::Win64;
  MedVar ThisP;
  ThisP.Kind = MedVar::Param;
  ThisP.TheArch = Arch::X64;
  ThisP.Id = 0;
  ThisP.Size = 8;
  ThisP.RegOff = x86reg::RCX;
  Func.Params.push_back(ThisP);
  Func.Blocks.resize(3);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {2, 1};
  addLiveIn(Func.Blocks[0], RCX0);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::LOAD, Table, MedVar::makeConst(0x140062ae8, 8)));
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_EQUAL, Cmp, Table, MedVar::makeConst(0, 8)));
  MedOp Guard;
  Guard.Opcode = NdOp::COND_BR;
  Guard.addInput(MedVar::makeConst(0x140001080, 8));
  Guard.addInput(Cmp);
  Func.Blocks[0].Ops.push_back(Guard);

  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  Func.Blocks[1].Ops.push_back(unary(NdOp::COPY, RCX1, Record));
  MedOp Box;
  Box.Opcode = NdOp::CALL;
  Box.Output = RAX1;
  Box.addInput(MedVar::makeConst(GetCatalog, 8));
  Func.Blocks[1].Ops.push_back(Box);
  Func.Blocks[1].Ops.push_back(unary(NdOp::COPY, RDX1, RAX1));
  MedOp Period;
  Period.Opcode = NdOp::CALL;
  Period.Output = reg(1, 2, 4, x86reg::RAX, Arch::X64);
  Period.addInput(MedVar::makeConst(GetPeriod, 8));
  Func.Blocks[1].Ops.push_back(Period);

  Func.Blocks[2].Id = 2;
  Func.Blocks[2].Preds = {0};
  MedOp Ret;
  Ret.Opcode = NdOp::RETURN;
  Func.Blocks[2].Ops.push_back(Ret);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{
      {GetCatalog, "CRecordData_GetCatalogBoxID"},
      {GetPeriod, "RecordCatalogBoxTable_GetPeriodID"}};
  std::map<va_t, int> RegArity{{GetCatalog, 1}, {GetPeriod, 2}};
  std::map<va_t, int> TotalArity{{GetCatalog, 1}, {GetPeriod, 2}};
  recoverCallAbi(Func, Arch::X64, Names, &Img, &RegArity, &TotalArity);

  ASSERT_EQ(Func.CallInfos.size(), 2u);
  ASSERT_GE(Func.CallInfos[1].Args.size(), 1u);
  EXPECT_EQ(Func.CallInfos[1].Args[0].Id, Table.Id);
  EXPECT_EQ(Func.CallInfos[1].Args[0].SSAVer, Table.SSAVer);
}

TEST(MedABIPass, Win64CallOnlyBlockRecoversPredR9AndHome) {
  constexpr va_t Callee = 0x140002000;
  const MedVar RSP1 = reg(4, 1, 8, x86reg::RSP, Arch::X64);
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 8, x86reg::RDX, Arch::X64);
  const MedVar R81 = reg(12, 1, 8, x86reg::R8, Arch::X64);
  const MedVar R91 = reg(13, 1, 8, x86reg::R9, Arch::X64);
  const MedVar ESI1 = reg(14, 1, 4, x86reg::RSI, Arch::X64);
  const MedVar Home = temp(50, 1, 8, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "getrecordname_concat";
  Func.CC = CallingConv::Win64;
  for (int I = 0; I < 2; ++I) {
    MedVar P;
    P.Kind = MedVar::Param;
    P.TheArch = Arch::X64;
    P.Id = I;
    P.Size = 8;
    P.RegOff = I == 0 ? x86reg::RCX : x86reg::RDX;
    Func.Params.push_back(P);
  }
  Func.Blocks.resize(2);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1};
  addLiveIn(Func.Blocks[0], RSP1);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RCX1, MedVar::makeConst(0x1000, 8)));
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RDX1, MedVar::makeConst(0xAAA, 8)));
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, R81, MedVar::makeConst(11, 4)));
  MedOp Helper;
  Helper.Opcode = NdOp::INDIR_CALL;
  Helper.addInput(MedVar::makeConst(0x140003000, 8));
  Func.Blocks[0].Ops.push_back(Helper);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, ESI1, MedVar::makeConst(7, 4)));
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_ADD, Home, RSP1, MedVar::makeConst(0x20, 8)));
  MedOp StoreHome;
  StoreHome.Opcode = NdOp::STORE;
  StoreHome.addInput(Home);
  StoreHome.addInput(ESI1);
  Func.Blocks[0].Ops.push_back(StoreHome);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, R91, MedVar::makeConst(0xBBB, 8)));
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(Callee, 8));
  Func.Blocks[1].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{{Callee, "Concatenate"}};
  recoverCallAbi(Func, Arch::X64, Names, &Img);

  const MedCallInfo *CI = nullptr;
  for (const auto &Cand : Func.CallInfos)
    if (Cand.TargetAddr == Callee)
      CI = &Cand;
  ASSERT_NE(CI, nullptr);
  ASSERT_EQ(CI->Args.size(), 5u) << CI->Args.size();
  EXPECT_TRUE(CI->Args[3].isConst());
  EXPECT_EQ(CI->Args[3].ConstVal, 0xBBBu);
  EXPECT_EQ(CI->Args[4].Id, ESI1.Id);
  EXPECT_EQ(CI->Args[4].SSAVer, ESI1.SSAVer);
}

TEST(MedABIPass, Win64CallOnlyIndirRecoversPredR9AndHome) {
  constexpr va_t Callee = 0x140002000;
  const MedVar RSP1 = reg(4, 1, 8, x86reg::RSP, Arch::X64);
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 8, x86reg::RDX, Arch::X64);
  const MedVar R81 = reg(12, 1, 8, x86reg::R8, Arch::X64);
  const MedVar R91 = reg(13, 1, 8, x86reg::R9, Arch::X64);
  const MedVar ESI1 = reg(14, 1, 4, x86reg::RSI, Arch::X64);
  const MedVar Home = temp(50, 1, 8, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "getrecordname_concat_iat";
  Func.CC = CallingConv::Win64;
  for (int I = 0; I < 2; ++I) {
    MedVar P;
    P.Kind = MedVar::Param;
    P.TheArch = Arch::X64;
    P.Id = I;
    P.Size = 8;
    P.RegOff = I == 0 ? x86reg::RCX : x86reg::RDX;
    Func.Params.push_back(P);
  }
  Func.Blocks.resize(2);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1};
  addLiveIn(Func.Blocks[0], RSP1);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RCX1, MedVar::makeConst(0x1000, 8)));
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RDX1, MedVar::makeConst(0xAAA, 8)));
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, R81, MedVar::makeConst(11, 4)));
  MedOp Helper;
  Helper.Opcode = NdOp::INDIR_CALL;
  Helper.addInput(MedVar::makeConst(0x140003000, 8));
  Func.Blocks[0].Ops.push_back(Helper);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, ESI1, MedVar::makeConst(7, 4)));
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_ADD, Home, RSP1, MedVar::makeConst(0x20, 8)));
  MedOp StoreHome;
  StoreHome.Opcode = NdOp::STORE;
  StoreHome.addInput(Home);
  StoreHome.addInput(ESI1);
  Func.Blocks[0].Ops.push_back(StoreHome);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, R91, MedVar::makeConst(0xBBB, 8)));
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  MedOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.addInput(MedVar::makeConst(Callee, 8));
  Func.Blocks[1].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{{Callee, "Concatenate"}};
  recoverCallAbi(Func, Arch::X64, Names, &Img);

  const MedCallInfo *CI = nullptr;
  for (const auto &Cand : Func.CallInfos)
    if (Cand.TargetAddr == Callee)
      CI = &Cand;
  ASSERT_NE(CI, nullptr);
  ASSERT_TRUE(CI->IsIndirect);
  ASSERT_EQ(CI->Args.size(), 5u) << CI->Args.size();
  EXPECT_TRUE(CI->Args[3].isConst());
  EXPECT_EQ(CI->Args[3].ConstVal, 0xBBBu);
  EXPECT_EQ(CI->Args[4].Id, ESI1.Id);
  EXPECT_EQ(CI->Args[4].SSAVer, ESI1.SSAVer);

  llvm::LLVMContext Ctx;
  auto Module = MedLLVMEmitter().emit({Func}, Ctx, Func.Name, Arch::X64, {},
                                      &Img, BinaryFormat::COFF);
  ASSERT_NE(Module, nullptr);
  unsigned FiveArgCalls = 0;
  for (const llvm::Function &Fn : *Module)
    for (const llvm::BasicBlock &BB : Fn)
      for (const llvm::Instruction &Inst : BB)
        if (const auto *ICall = llvm::dyn_cast<llvm::CallInst>(&Inst))
          if (ICall->arg_size() == 5)
            ++FiveArgCalls;
  EXPECT_EQ(FiveArgCalls, 1u);
}

TEST(MedABIPass, Win64IndirCallOnlyRecoversPredRcxRdx) {
  constexpr va_t Callee = 0x1400329d8;
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX1 = reg(11, 1, 8, x86reg::RDX, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "getrecordname_cstr";
  Func.CC = CallingConv::Win64;
  MedVar ThisP;
  ThisP.Kind = MedVar::Param;
  ThisP.TheArch = Arch::X64;
  ThisP.Id = 0;
  ThisP.Size = 8;
  ThisP.RegOff = x86reg::RCX;
  Func.Params.push_back(ThisP);
  Func.Blocks.resize(2);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1};
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RCX1, MedVar::makeConst(0x1000, 8)));
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RDX1, MedVar::makeConst(0x2000, 8)));
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  MedOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.addInput(MedVar::makeConst(Callee, 8));
  Func.Blocks[1].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{{Callee, "CSimpleStringT_cstr"}};
  recoverCallAbi(Func, Arch::X64, Names, &Img);

  const MedCallInfo *CI = nullptr;
  for (const auto &Cand : Func.CallInfos)
    if (Cand.IsIndirect)
      CI = &Cand;
  ASSERT_NE(CI, nullptr);
  ASSERT_EQ(CI->Args.size(), 2u) << CI->Args.size();
  EXPECT_TRUE(CI->Args[0].isConst());
  EXPECT_EQ(CI->Args[0].ConstVal, 0x1000u);
  EXPECT_TRUE(CI->Args[1].isConst());
  EXPECT_EQ(CI->Args[1].ConstVal, 0x2000u);
}

TEST(MedABIPass, Win64SameBlockRdxRecoversPredSetupR8) {
  constexpr va_t Callee = 0x140002000;
  const MedVar RCX1 = reg(10, 1, 8, x86reg::RCX, Arch::X64);
  const MedVar RDX2 = reg(11, 2, 8, x86reg::RDX, Arch::X64);
  const MedVar R81 = reg(12, 1, 8, x86reg::R8, Arch::X64);
  const MedVar RBP1 = reg(20, 1, 8, x86reg::RBP, Arch::X64);

  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "getrecordname_aux";
  Func.CC = CallingConv::Win64;
  for (int I = 0; I < 2; ++I) {
    MedVar P;
    P.Kind = MedVar::Param;
    P.TheArch = Arch::X64;
    P.Id = I;
    P.Size = 8;
    P.RegOff = I == 0 ? x86reg::RCX : x86reg::RDX;
    Func.Params.push_back(P);
  }
  Func.Blocks.resize(2);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1};
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, RCX1, MedVar::makeConst(0x140005000, 8)));
  Func.Blocks[0].Ops.push_back(
      binary(NdOp::INT_ADD, R81, RBP1, MedVar::makeConst(0x40, 8)));
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  Func.Blocks[1].Ops.push_back(
      unary(NdOp::COPY, RDX2, MedVar::makeConst(0xCF1, 4)));
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(Callee, 8));
  Func.Blocks[1].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  const std::map<va_t, std::string> Names{{Callee, "LookupTextW"}};
  recoverCallAbi(Func, Arch::X64, Names, &Img);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 3u) << Func.CallInfos[0].Args.size();
  EXPECT_EQ(Func.CallInfos[0].Args[2].Id, R81.Id);
  EXPECT_EQ(Func.CallInfos[0].Args[2].SSAVer, R81.SSAVer);
}

TEST(MedABIPass, PromotedRegisterParamsRebaseMutableStackHomes) {
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "mixed_regparm_mutable_stack_forwarder";
  Func.Blocks.resize(1);
  Func.Blocks[0].Id = 0;
  for (int I = 0; I < 3; ++I) {
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = I;
    Param.RegOff = kNoParamReg;
    Param.Size = TRI.PointerSize;
    Param.TheArch = TheArch;
    Func.Params.push_back(Param);
  }
  Func.MutableStackParamHomes = {{0, 4}, {2, 12}};

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = reg(1, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  Func.Blocks[0].Ops.push_back(Call);

  const std::map<va_t, std::string> Names{{Callee, "regparm_callee"}};
  std::map<va_t, int> RegArity{{Callee, 2}};
  std::map<va_t, int> TotalArity{{Callee, 5}};
  recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

  ASSERT_EQ(Func.Params.size(), 5u);
  EXPECT_EQ(Func.Params[0].RegOff, TRI.IntParamRegs[0]);
  EXPECT_EQ(Func.Params[1].RegOff, TRI.IntParamRegs[1]);
  EXPECT_EQ(Func.MutableStackParamHomes,
            (std::vector<std::pair<int, int64_t>>{{2, 4}, {4, 12}}));
}

struct CallStackProofCase {
  static constexpr va_t Callee = 0x2000;
  Arch A;
  const TargetRegInfo &TRI;
  MedFunc F;
  MedVar EntrySP;
  int NextId = 100;

  explicit CallStackProofCase(Arch TheArch = Arch::X86)
      : A(TheArch), TRI(getTargetRegInfo(A)) {
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    F.Blocks[0].Id = 0;
    F.Blocks[0].StartAddr = F.Entry;
    EntrySP = reg(10, 0, TRI.PointerSize, TRI.StackPointer, A);
    addLiveIn(block(), EntrySP);
  }
  MedBlock &block() { return F.Blocks.back(); }
  MedVar arithmetic(NdOp Opcode, MedVar Left, MedVar Right) {
    const auto Out = temp(NextId++, 0, TRI.PointerSize, A);
    block().Ops.push_back(binary(Opcode, Out, Left, Right));
    return Out;
  }
  MedVar constant(uint64_t Value) {
    return MedVar::makeConst(Value, TRI.PointerSize);
  }
  MedVar setSP(NdOp Opcode, MedVar Left, MedVar Right) {
    const auto Out = reg(10, NextId++, TRI.PointerSize, TRI.StackPointer, A);
    block().Ops.push_back(binary(Opcode, Out, Left, Right));
    return Out;
  }
  MedVar slice(MedVar Input, unsigned ByteOffset) {
    const auto Wide = temp(NextId++, 0, TRI.PointerSize * 2, A);
    const auto Out = temp(NextId++, 0, TRI.PointerSize, A);
    block().Ops.push_back(unary(NdOp::INT_ZEXT, Wide, Input));
    block().Ops.push_back(
        binary(NdOp::SUBBYTES, Out, Wide, constant(ByteOffset)));
    return Out;
  }
  void store(MedVar Address, uint64_t Value = 42) {
    MedOp Op;
    Op.Opcode = NdOp::STORE;
    Op.addInput(Address);
    Op.addInput(constant(Value));
    block().Ops.push_back(Op);
  }
  void call(bool Indirect = false) {
    MedOp Op;
    Op.Opcode = Indirect ? NdOp::INDIR_CALL : NdOp::CALL;
    Op.addInput(constant(Callee));
    block().Ops.push_back(Op);
  }
  void recoverCdecl(bool Expected) {
    call();
    std::map<va_t, int> Registers{{Callee, 0}}, Total{{Callee, 1}};
    recoverCallAbi(F, A, {{Callee, "stack_proof_callee"}}, nullptr, &Registers,
                   &Total);
    ASSERT_EQ(F.CallInfos.size(), 1U);
    ASSERT_FALSE(F.CallInfos[0].IsIndirect);
    ASSERT_EQ(F.CallInfos[0].TargetAddr, Callee);
    const auto &Args = F.CallInfos[0].Args;
    // The declared one-argument contract keeps its position even when no
    // outgoing address is proved. It must not acquire the unrelated store.
    ASSERT_EQ(Args.size(), 1U);
    if (Expected) {
      ASSERT_TRUE(Args[0].isConst());
      EXPECT_EQ(Args[0].ConstVal, 42U);
      EXPECT_EQ(Args[0].Size, TRI.PointerSize);
    } else {
      EXPECT_EQ(Args[0].Kind, MedVar::Unspecified);
      EXPECT_EQ(Args[0].Size, TRI.PointerSize);
      EXPECT_EQ(Args[0].TheArch, A);
    }
  }
};

TEST(MedABIPass, CallStackAbsoluteStepsRespectOperandRoles) {
  for (unsigned Mode = 0; Mode < 7; ++Mode) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C;
    if (Mode == 0)
      C.NextId =
          0; // A real Temp0 definition must not match STORE's empty output.
    const auto Lower = C.arithmetic(NdOp::INT_SUB, C.EntrySP, C.constant(32));
    const auto Current = C.setSP(NdOp::INT_SUB, C.EntrySP, C.constant(16));
    MedVar Address;
    switch (Mode) {
    case 0:
      Address = C.arithmetic(NdOp::INT_ADD, Lower, C.constant(16));
      break;
    case 1:
      Address = C.arithmetic(NdOp::INT_ADD, C.constant(16), Lower);
      break;
    case 2:
      Address = C.arithmetic(NdOp::INT_SUB, C.EntrySP, C.constant(16));
      break;
    case 3:
      Address = C.arithmetic(NdOp::INT_SUB, C.constant(16), C.EntrySP);
      break;
    case 6:
      Address = Lower;
      break; // Proven negative relative offset stays negative.
    default:
      Address = C.slice(Current, Mode == 4 ? 0 : 1);
      break;
    }
    C.store(Address);
    C.recoverCdecl(Mode != 3 && Mode != 5 && Mode != 6);
  }
}

TEST(MedABIPass, CallStackRelativeMapRetainsOnlyProvenPrefixes) {
  for (unsigned Mode = 0; Mode < 4; ++Mode) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C;
    const auto Unknown = C.setSP(NdOp::INT_XOR, C.EntrySP, C.constant(16));
    const auto Current = Mode == 2
                             ? C.setSP(NdOp::INT_SUB, C.constant(16), Unknown)
                             : C.setSP(NdOp::INT_SUB, Unknown, C.constant(16));
    MedVar Address = Current;
    if (Mode == 1)
      Address = C.arithmetic(NdOp::INT_SUB, Unknown, C.constant(16));
    if (Mode == 2)
      Address = C.arithmetic(NdOp::INT_SUB, Unknown, C.constant(16));
    if (Mode == 3)
      Address = C.arithmetic(NdOp::INT_SUB, C.constant(16), Current);
    C.store(Address);
    C.recoverCdecl(Mode < 2);
  }
}

TEST(MedABIPass, CallStackUnknownBasisDoesNotInventLegacySlots) {
  for (unsigned Mode = 0; Mode < 4; ++Mode) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C;
    const auto Current = C.setSP(NdOp::INT_XOR, C.EntrySP, C.constant(16));
    const auto Basis = Mode < 2 ? C.EntrySP : Current;
    const auto Address =
        Mode % 2 == 0 ? Basis
                      : C.arithmetic(NdOp::INT_ADD, Basis, C.constant(0));
    C.store(Address);
    C.recoverCdecl(Mode >= 2);
  }
}

TEST(MedABIPass, DarwinImportRequiresProvenOutgoingStack) {
  for (bool CurrentAddress : {false, true}) {
    SCOPED_TRACE(CurrentAddress);
    CallStackProofCase C(Arch::AArch64);
    const auto Current = C.setSP(NdOp::INT_XOR, C.EntrySP, C.constant(16));
    C.store(CurrentAddress ? Current : C.EntrySP);
    const auto Arg0 = reg(20, 1, 8, C.TRI.IntParamRegs[0], C.A);
    C.block().Ops.push_back(unary(NdOp::COPY, Arg0, C.constant(7)));
    C.call();
    BinaryImage Img;
    Img.Arch = C.A;
    Img.Format = BinaryFormat::MachO;
    Import Imported;
    Imported.Name = "unknown_stack_proof_import";
    Imported.IATAddr = C.Callee;
    Img.Imports.push_back(Imported);
    recoverCallAbi(C.F, C.A, {{C.Callee, Imported.Name}}, &Img);
    ASSERT_EQ(C.F.CallInfos.size(), 1U);
    const auto &Info = C.F.CallInfos[0];
    ASSERT_FALSE(Info.IsIndirect);
    EXPECT_EQ(Info.VarArgFixedCount, CurrentAddress ? 1 : -1);
    ASSERT_EQ(Info.Args.size(), CurrentAddress ? 2U : 1U);
    ASSERT_TRUE(Info.Args[0].isConst());
    EXPECT_EQ(Info.Args[0].ConstVal, 7U);
    EXPECT_EQ(Info.Args[0].Size, 8U);
    if (CurrentAddress) {
      ASSERT_TRUE(Info.Args[1].isConst());
      EXPECT_EQ(Info.Args[1].ConstVal, 42U);
    }
  }
}

TEST(MedABIPass, DarwinPredecessorSlotsRequireKnownCallStack) {
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C(Arch::AArch64);
    C.F.Blocks.resize(4);
    for (int I = 0; I < 4; ++I)
      C.F.Blocks[I].Id = I;
    C.F.Blocks[0].Succs = {1, 2};
    for (int I : {1, 2}) {
      C.F.Blocks[I].Preds = {0};
      C.F.Blocks[I].Succs = {3};
    }
    C.block().Preds = {1, 2};
    const uint64_t Offset = Mode == 2 ? 0x7fffffffffffffffULL : 0;
    const auto Slot = temp(20, 0, 8, C.A);
    C.F.Blocks[0].Ops.push_back(
        binary(NdOp::INT_ADD, Slot, C.EntrySP, C.constant(Offset)));
    const auto OverflowSlot = temp(21, 0, 8, C.A);
    if (Mode == 2)
      C.F.Blocks[0].Ops.push_back(binary(NdOp::INT_ADD, OverflowSlot, C.EntrySP,
                                         C.constant(0x8000000000000007ULL)));
    for (int I : {1, 2}) {
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(Slot);
      Store.addInput(C.constant(I == 1 ? 42 : 84));
      C.F.Blocks[I].Ops.push_back(Store);
      if (Mode == 2) {
        Store.Inputs[0] = OverflowSlot;
        Store.Inputs[1] = C.constant(99);
        C.F.Blocks[I].Ops.push_back(Store);
      }
    }
    C.setSP(Mode == 1 ? NdOp::INT_XOR : NdOp::INT_ADD, C.EntrySP,
            C.constant(Mode == 1 ? 16 : Offset));
    const auto Arg0 = reg(30, 1, 8, C.TRI.IntParamRegs[0], C.A);
    C.block().Ops.push_back(unary(NdOp::COPY, Arg0, C.constant(7)));
    C.call();
    BinaryImage Img;
    Img.Arch = C.A;
    Img.Format = BinaryFormat::MachO;
    std::map<va_t, int> Registers{{C.Callee, 1}};
    std::map<va_t, bool> Variadic{{C.Callee, true}};
    recoverCallAbi(C.F, C.A, {{C.Callee, "user_stack_variadic"}}, &Img,
                   &Registers, nullptr, nullptr, nullptr, nullptr, nullptr,
                   &Variadic);
    ASSERT_EQ(C.F.CallInfos.size(), 1U);
    const auto &Info = C.F.CallInfos[0];
    EXPECT_EQ(Info.VarArgFixedCount, 1);
    ASSERT_EQ(Info.Args.size(), Mode == 1 ? 1U : 2U);
    ASSERT_TRUE(Info.Args[0].isConst());
    EXPECT_EQ(Info.Args[0].ConstVal, 7U);
    EXPECT_EQ(Info.Args[0].Size, 8U);
    if (Mode != 1) {
      const PhiNode *Recovered = nullptr;
      for (const auto &Phi : C.block().Phis)
        if (Phi.Output.Kind == Info.Args[1].Kind &&
            Phi.Output.Id == Info.Args[1].Id &&
            Phi.Output.SSAVer == Info.Args[1].SSAVer)
          Recovered = &Phi;
      ASSERT_NE(Recovered, nullptr);
      ASSERT_EQ(Recovered->Args.size(), 2U);
      std::map<int, uint64_t> Values;
      for (const auto &[Pred, Value] : Recovered->Args) {
        ASSERT_TRUE(Value.isConst());
        Values.emplace(Pred, Value.ConstVal);
      }
      EXPECT_EQ(Values, (std::map<int, uint64_t>{{1, 42}, {2, 84}}));
      // Mode2 reaches slot1: CallSpDelta + 8 is not representable, so the
      // predecessor's value99 must never become a third argument.
    }
  }
}

TEST(MedABIPass, IndirectSretRequiresLatestFrameDerivedSetup) {
  for (unsigned Mode = 0; Mode < 7; ++Mode) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C(Arch::AArch64);
    const auto FP = reg(20, 0, 8, C.TRI.FramePointer, C.A);
    addLiveIn(C.block(), FP);
    C.store(C.EntrySP);
    const auto Arg0 = reg(30, 1, 8, C.TRI.IntParamRegs[0], C.A);
    C.block().Ops.push_back(unary(NdOp::COPY, Arg0, C.constant(7)));
    const auto Result = reg(40, 1, 8, C.TRI.indirectResultReg(), C.A);
    if (Mode == 5) {
      auto Older = Result;
      Older.SSAVer = 0;
      C.block().Ops.push_back(
          binary(NdOp::INT_ADD, Older, C.EntrySP, C.constant(16)));
    }
    MedVar Value;
    if (Mode < 2)
      Value = C.arithmetic(NdOp::INT_ADD, Mode == 0 ? C.EntrySP : FP,
                           C.constant(16));
    else if (Mode == 2)
      Value = C.arithmetic(NdOp::INT_SUB, C.constant(16), C.EntrySP);
    else if (Mode == 3 || Mode == 6)
      Value = C.slice(C.EntrySP, Mode == 3 ? 1 : 0);
    else
      Value = C.constant(99);
    C.block().Ops.push_back(unary(NdOp::COPY, Result, Value));
    C.call(true);
    BinaryImage Img;
    Img.Arch = C.A;
    Img.Format = BinaryFormat::MachO;
    recoverCallAbi(C.F, C.A, {}, &Img);
    ASSERT_EQ(C.F.CallInfos.size(), 1U);
    const auto &Info = C.F.CallInfos[0];
    ASSERT_TRUE(Info.IsIndirect);
    const bool Sret = Mode < 2 || Mode == 6;
    EXPECT_EQ(Info.VarArgFixedCount, Sret ? -1 : 1);
    ASSERT_EQ(Info.Args.size(), 2U);
    ASSERT_TRUE(Info.Args[0].isConst());
    EXPECT_EQ(Info.Args[0].ConstVal, 7U);
    EXPECT_EQ(Info.Args[0].Size, 8U);
    if (Sret) {
      // Argument recovery forwards the value copied into X8, just as it
      // forwards the ordinary argument's constant. The value, not the
      // redundant register copy's SSA identity, is the result buffer.
      EXPECT_EQ(Info.Args[1], Value);
    } else {
      ASSERT_TRUE(Info.Args[1].isConst());
      EXPECT_EQ(Info.Args[1].ConstVal, 42U);
    }
  }
}

TEST(MedABIPass, DirectSretUsesDeclaredCalleeContract) {
  CallStackProofCase C(Arch::AArch64);
  const auto Arg0 = reg(30, 1, 8, C.TRI.IntParamRegs[0], C.A);
  const auto Result = reg(40, 1, 8, C.TRI.indirectResultReg(), C.A);
  C.block().Ops.push_back(unary(NdOp::COPY, Arg0, C.constant(7)));
  // A direct callee's declared result contract does not require a local
  // frame-derived proof for the supplied result address.
  C.block().Ops.push_back(unary(NdOp::COPY, Result, C.constant(0x9000)));
  C.call();
  std::map<va_t, int> Registers{{C.Callee, 1}}, Total{{C.Callee, 1}};
  std::map<va_t, bool> Sret{{C.Callee, true}};
  recoverCallAbi(C.F, C.A, {{C.Callee, "declared_sret"}}, nullptr, &Registers,
                 &Total, nullptr, nullptr, nullptr, &Sret);
  ASSERT_EQ(C.F.CallInfos.size(), 1U);
  ASSERT_FALSE(C.F.CallInfos[0].IsIndirect);
  const auto &Args = C.F.CallInfos[0].Args;
  ASSERT_EQ(Args.size(), 2U);
  ASSERT_TRUE(Args[0].isConst());
  EXPECT_EQ(Args[0].ConstVal, 7U);
  EXPECT_EQ(Args[0].Size, 8U);
  ASSERT_TRUE(Args[1].isConst());
  EXPECT_EQ(Args[1].ConstVal, 0x9000U);
  EXPECT_EQ(Args[1].Size, 8U);
}

TEST(MedABIPass, IndirectResultSetupSurvivesCallSiteBlockSplits) {
  for (bool Indirect : {false, true}) {
    SCOPED_TRACE(Indirect);
    CallStackProofCase C(Arch::AArch64);
    const auto Arg0 = reg(30, 1, 8, C.TRI.IntParamRegs[0], C.A);
    const auto Result = reg(40, 1, 8, C.TRI.indirectResultReg(), C.A);
    C.block().Ops.push_back(unary(NdOp::COPY, Arg0, C.constant(7)));
    C.block().Ops.push_back(
        binary(NdOp::INT_ADD, Result, C.EntrySP, C.constant(32)));
    C.block().Succs = {1};
    C.F.Blocks.emplace_back();
    C.block().Id = 1;
    C.block().Preds = {0};
    C.call(Indirect);
    std::map<va_t, int> Registers{{C.Callee, 1}}, Total{{C.Callee, 1}};
    std::map<va_t, bool> Sret{{C.Callee, true}};
    recoverCallAbi(C.F, C.A, {{C.Callee, "result_callee"}}, nullptr, &Registers,
                   &Total, nullptr, nullptr, nullptr, &Sret);
    ASSERT_EQ(C.F.CallInfos.size(), 1U);
    const auto &Args = C.F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 2U)
        << "first operand id=" << (Args.empty() ? -1 : Args.front().Id)
        << ", kind=" << (Args.empty() ? -1 : int(Args.front().Kind));
    EXPECT_EQ(Args.back(), Result);
    EXPECT_EQ(C.F.CallInfos.front().VarArgFixedCount, -1);
  }
}

TEST(MedABIPass, IndirectResultSetupStopsAtClobbersAndAmbiguousJoins) {
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C(Arch::AArch64);
    const auto Result = reg(40, 1, 8, C.TRI.indirectResultReg(), C.A);
    C.block().Ops.push_back(
        binary(NdOp::INT_ADD, Result, C.EntrySP, C.constant(32)));
    if (Mode == 0)
      C.call();
    if (Mode == 1) {
      auto Scratch = Result;
      Scratch.SSAVer = 2;
      C.block().Ops.push_back(unary(NdOp::COPY, Scratch, C.constant(99)));
    }
    C.block().Succs = {2};
    if (Mode == 2) {
      C.F.Blocks.emplace_back();
      C.block().Id = 1;
      C.block().Succs = {2};
    }
    C.F.Blocks.emplace_back();
    C.block().Id = 2;
    C.block().Preds = Mode == 2 ? std::vector<int>{0, 1} : std::vector<int>{0};
    const auto Arg0 = reg(30, 1, 8, C.TRI.IntParamRegs[0], C.A);
    C.block().Ops.push_back(unary(NdOp::COPY, Arg0, C.constant(7)));
    C.call(true);
    recoverCallAbi(C.F, C.A, {});
    ASSERT_FALSE(C.F.CallInfos.empty());
    const auto &Call = C.F.CallInfos.back();
    ASSERT_TRUE(Call.IsIndirect);
    ASSERT_EQ(Call.Args.size(), 1U);
    EXPECT_TRUE(Call.Args[0].isConst());
    EXPECT_EQ(Call.Args[0].ConstVal, 7U);
  }
}

TEST(MedABIPass, MissingDeclaredResultStorageRemainsAnExplicitArgument) {
  CallStackProofCase C(Arch::AArch64);
  const auto Arg0 = reg(30, 1, 8, C.TRI.IntParamRegs[0], C.A);
  C.block().Ops.push_back(unary(NdOp::COPY, Arg0, C.constant(7)));
  C.call();
  std::map<va_t, int> Registers{{C.Callee, 1}}, Total{{C.Callee, 1}};
  std::map<va_t, bool> Sret{{C.Callee, true}};
  recoverCallAbi(C.F, C.A, {{C.Callee, "declared_sret"}}, nullptr, &Registers,
                 &Total, nullptr, nullptr, nullptr, &Sret);
  ASSERT_EQ(C.F.CallInfos.size(), 1U);
  const auto &Args = C.F.CallInfos.front().Args;
  ASSERT_EQ(Args.size(), 2U);
  EXPECT_EQ(Args.back().Kind, MedVar::Unspecified);
  EXPECT_EQ(Args.back().Size, 8U);
}

TEST(MedABIPass, CallStackOffsetArithmeticRejectsOverflow) {
  // The fourth overflow edge (cross-predecessor target addition) is checked
  // in DarwinPredecessorSlotsRequireKnownCallStack mode2, including its
  // successful slot0 so rejection cannot hide failure to enter that consumer.
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C(Arch::AArch64);
    MedVar Address;
    if (Mode == 0) {
      // Forward tracing: max + 1 cannot form an entry-relative coordinate.
      const auto High = C.arithmetic(NdOp::INT_ADD, C.EntrySP,
                                     C.constant(0x7fffffffffffffffULL));
      Address = C.arithmetic(NdOp::INT_ADD, High, C.constant(1));
    } else if (Mode == 1) {
      // Reverse map: recovering Unknown from Unknown + min would require -min.
      const auto Unknown = C.setSP(NdOp::INT_XOR, C.EntrySP, C.constant(16));
      C.setSP(NdOp::INT_ADD, Unknown, C.constant(0x8000000000000000ULL));
      Address = Unknown;
    } else {
      // Both absolute coordinates are known; 0 - min overflows and must not
      // be replaced by a different fallback interpretation.
      C.setSP(NdOp::INT_ADD, C.EntrySP, C.constant(0x8000000000000000ULL));
      Address = C.EntrySP;
    }
    C.store(Address);
    const auto Arg0 = reg(30, 1, 8, C.TRI.IntParamRegs[0], C.A);
    C.block().Ops.push_back(unary(NdOp::COPY, Arg0, C.constant(7)));
    C.call();
    BinaryImage Img;
    Img.Arch = C.A;
    Img.Format = BinaryFormat::MachO;
    std::map<va_t, int> Registers{{C.Callee, 1}};
    std::map<va_t, bool> Variadic{{C.Callee, true}};
    recoverCallAbi(C.F, C.A, {{C.Callee, "user_stack_variadic"}}, &Img,
                   &Registers, nullptr, nullptr, nullptr, nullptr, nullptr,
                   &Variadic);
    ASSERT_EQ(C.F.CallInfos.size(), 1U);
    const auto &Info = C.F.CallInfos[0];
    EXPECT_EQ(Info.VarArgFixedCount, 1);
    ASSERT_EQ(Info.Args.size(), 1U);
    ASSERT_TRUE(Info.Args[0].isConst());
    EXPECT_EQ(Info.Args[0].ConstVal, 7U);
    EXPECT_EQ(Info.Args[0].Size, 8U);
  }
}

TEST(MedABIPass, Win32StreamLookupPreservesOnlyOuterPushedWords) {
  enum class Lookup {
    Stdio,
    Stderr,
    OtherModule,
    OtherImport,
    OtherSlot,
    OtherIndex,
    OtherResult,
    Aliased
  };
  for (auto Kind : {Lookup::Stdio, Lookup::Stderr, Lookup::OtherModule,
                    Lookup::OtherImport, Lookup::OtherSlot, Lookup::OtherIndex,
                    Lookup::OtherResult, Lookup::Aliased}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    CallStackProofCase C;
    BinaryImage Image;
    Image.Arch = C.A;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    Import Stream;
    Stream.Module = Kind == Lookup::OtherModule ? "other.dll" : "ucrtbase.dll";
    Stream.Name = Kind == Lookup::OtherImport ? "other" : "__acrt_iob_func";
    Stream.IATAddr = 0x3000;
    Image.Imports.push_back(Stream);
    const auto Word = C.constant(C.TRI.PointerSize);
    auto SP = C.EntrySP;
    const auto Push = [&](MedVar V) {
      SP = C.setSP(NdOp::INT_SUB, SP, Word);
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(SP);
      Store.addInput(V);
      C.block().Ops.push_back(Store);
    };
    Push(C.constant(44));
    Push(C.constant(0));
    Push(C.constant(22));
    Push(C.constant(Kind == Lookup::OtherIndex ? 9
                    : Kind == Lookup::Stderr   ? 2
                                               : 1));
    const auto Result = reg(40, 1, C.TRI.PointerSize, C.TRI.IntReturnReg, C.A);
    MedOp Getter;
    Getter.Opcode = NdOp::INDIR_CALL;
    Getter.Output = Result;
    Getter.Addr = C.F.Entry + 0x10;
    Getter.CalleeStackArgs = 1;
    Getter.addInput(C.constant(Stream.IATAddr));
    C.block().Ops.push_back(Getter);
    SP = C.setSP(NdOp::INT_ADD, SP,
                 Kind == Lookup::OtherSlot ? C.constant(8) : Word);
    if (Kind == Lookup::Aliased) {
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(Result);
      Store.addInput(C.constant(55));
      C.block().Ops.push_back(Store);
    }
    Push(Kind == Lookup::OtherResult ? C.constant(6) : Result);
    C.call();
    C.block().Ops.back().Addr = C.F.Entry + 0x20;
    std::map<va_t, int> Registers{{C.Callee, 0}}, Total{{C.Callee, 4}};
    recoverCallAbi(C.F, C.A,
                   {{C.Callee, "send"}, {Stream.IATAddr, Stream.Name}}, &Image,
                   &Registers, &Total);
    ASSERT_EQ(C.F.CallInfos.size(), 2U);
    const auto &Args = C.F.CallInfos.back().Args;
    ASSERT_EQ(Args.size(), 4U);
    const bool Preserved = Kind == Lookup::Stdio || Kind == Lookup::Stderr;
    if (Preserved)
      EXPECT_GE(C.F.FrameSize, 4 * C.TRI.PointerSize);
    for (size_t K = 1; K < Args.size(); ++K) {
      if (Preserved) {
        ASSERT_TRUE(Args[K].isConst());
        EXPECT_EQ(Args[K].ConstVal, K == 1 ? 22U : K == 2 ? 0U : 44U);
      } else {
        EXPECT_EQ(Args[K].Kind, MedVar::Unspecified);
      }
    }
  }
}

TEST(MedABIPass, OnlyPushedWordsExtendAnI386VariadicCall) {
  for (bool ThroughFrame : {false, true}) {
    for (bool Variadic : {false, true}) {
      SCOPED_TRACE(ThroughFrame);
      SCOPED_TRACE(Variadic);
      CallStackProofCase C;
      const auto Word = C.constant(C.TRI.PointerSize);
      const auto FP = reg(11, 1, C.TRI.PointerSize, x86reg::RBP, C.A);
      C.block().Ops.push_back(unary(NdOp::COPY, FP, C.EntrySP));
      auto SP = C.setSP(NdOp::INT_SUB, C.EntrySP, Word);
      C.store(ThroughFrame ? C.arithmetic(NdOp::INT_SUB, FP, Word) : SP, 17);
      // The word remains live across a call that takes no arguments.
      constexpr va_t Inner = 0x3000;
      C.block().Ops.push_back(unary(NdOp::CALL, {}, C.constant(Inner)));
      SP = C.setSP(NdOp::INT_SUB, SP, Word);
      C.store(SP, 7);
      C.call();

      BinaryImage Img;
      Img.Arch = C.A;
      Img.Format = BinaryFormat::COFF;
      Img.Bits = Bitness::Bits32;
      std::map<va_t, int> Registers{{C.Callee, 0}, {Inner, 0}};
      std::map<va_t, int> Total{{C.Callee, Variadic ? 1 : 2}, {Inner, 0}};
      std::map<va_t, bool> Variable{{C.Callee, Variadic}};
      recoverCallAbi(C.F, C.A, {{C.Callee, "outer"}, {Inner, "inner"}}, &Img,
                     &Registers, &Total, nullptr, nullptr, nullptr, nullptr,
                     &Variable);
      ASSERT_EQ(C.F.CallInfos.size(), 2U);
      const auto &Args = C.F.CallInfos.back().Args;
      ASSERT_EQ(Args.size(), ThroughFrame && Variadic ? 1U : 2U);
      ASSERT_TRUE(Args[0].isConst());
      EXPECT_EQ(Args[0].ConstVal, 7U);
      if (Args.size() == 2) {
        ASSERT_TRUE(Args[1].isConst());
        EXPECT_EQ(Args[1].ConstVal, 17U);
      }
    }
  }
}

TEST(MedABIPass, Win32PushSurvivesOnlyAProvenImageStore) {
  constexpr Arch A = Arch::X86;
  constexpr va_t Callee = 0x2000;
  constexpr va_t Global = 0x4040b0;
  const auto &TRI = getTargetRegInfo(A);
  enum class Write {
    Object,
    Scalar,
    PastEnd,
    Unmapped,
    Executable,
    Atomic,
    Ordered,
    BeyondBudget,
    DuplicateEdge,
    MissingEdge
  };
  for (Write W :
       {Write::Object, Write::Scalar, Write::PastEnd, Write::Unmapped,
        Write::Executable, Write::Atomic, Write::Ordered, Write::BeyondBudget,
        Write::DuplicateEdge, Write::MissingEdge}) {
    SCOPED_TRACE(static_cast<int>(W));
    BinaryImage Img;
    Img.Arch = A;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits32;
    Segment Data;
    Data.VA = Global;
    Data.Size = W == Write::PastEnd ? 3 : 4;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    if (W == Write::Executable)
      Data.Flags = Data.Flags | SegmentFlags::Executable;
    if (W != Write::Unmapped)
      Img.Segments.push_back(Data);

    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(2);
    MedBlock &Entry = F.Blocks.front();
    Entry.Id = 0;
    Entry.StartAddr = F.Entry;
    Entry.Succs = {1};
    const MedVar SP = reg(10, 0, TRI.PointerSize, TRI.StackPointer, A);
    const MedVar Pushed = reg(10, 1, TRI.PointerSize, TRI.StackPointer, A);
    addLiveIn(Entry, SP);
    Entry.Ops.push_back(
        binary(NdOp::INT_SUB, Pushed, SP, MedVar::makeConst(4, 4)));
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(Pushed);
    Store.addInput(MedVar::makeConst(17, 4));
    Entry.Ops.push_back(Store);
    Store.Inputs[0] = MedVar::makeConst(
        Global, 8,
        W == Write::Scalar ? ConstantAddressProvenance::Scalar
                           : ConstantAddressProvenance::DataAddress);
    Store.Inputs[1] = MedVar::makeConst(0, 4);
    if (W == Write::Atomic)
      Store.Opcode = NdOp::ATOMIC_XCHG;
    if (W == Write::Ordered)
      Store.MemoryOrdering = NdMemoryOrdering::Release;
    Entry.Ops.push_back(Store);
    if (W == Write::BeyondBudget)
      Entry.Ops.insert(Entry.Ops.end(), limits::kMaxCallSetupStackProofWork,
                       MedOp{});

    MedBlock &Next = F.Blocks.back();
    Next.Id = 1;
    Next.StartAddr = F.Entry + 0x10;
    Next.Preds = {0};
    if (W == Write::DuplicateEdge)
      Next.Preds.push_back(0);
    if (W == Write::MissingEdge)
      Entry.Succs.clear();
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Next.StartAddr;
    Call.Output = reg(30, 0, TRI.PointerSize, TRI.IntReturnReg, A);
    Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
    Next.Ops.push_back(Call);
    std::map<va_t, int> Registers{{Callee, 0}}, Total{{Callee, 1}};
    recoverCallAbi(F, A, {{Callee, "callee"}}, &Img, &Registers, &Total);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    const bool Recovered =
        !Args.empty() && Args[0].isConst() && Args[0].ConstVal == 17;
    EXPECT_EQ(Recovered, W == Write::Object);
  }
}

TEST(MedABIPass, X86CdeclRecoversStackAddressesDefinedInPredecessor) {
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "cross_block_cdecl_arguments";
  Func.Blocks.resize(2);

  MedBlock &Entry = Func.Blocks[0];
  Entry.Id = 0;
  Entry.Succs = {1};
  const MedVar EntrySP = reg(10, 0, TRI.PointerSize, TRI.StackPointer, TheArch);
  addLiveIn(Entry, EntrySP);
  const MedVar CallSP = temp(20, 0, TRI.PointerSize, TheArch);
  Entry.Ops.push_back(
      binary(NdOp::INT_SUB, CallSP, EntrySP,
             MedVar::makeConst(3 * TRI.PointerSize, TRI.PointerSize)));
  const MedVar UpdatedSP =
      reg(10, 1, TRI.PointerSize, TRI.StackPointer, TheArch);
  Entry.Ops.push_back(unary(NdOp::COPY, UpdatedSP, CallSP));

  std::vector<MedVar> SlotAddresses;
  for (int I = 0; I < 3; ++I) {
    MedVar Address = temp(21 + I, 0, TRI.PointerSize, TheArch);
    Entry.Ops.push_back(
        binary(NdOp::INT_ADD, Address, CallSP,
               MedVar::makeConst(static_cast<uint64_t>(I * TRI.PointerSize),
                                 TRI.PointerSize)));
    SlotAddresses.push_back(Address);
  }

  MedBlock &CallBlock = Func.Blocks[1];
  CallBlock.Id = 1;
  CallBlock.Preds = {0};
  for (int I = 0; I < 3; ++I) {
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(SlotAddresses[I]);
    Store.addInput(MedVar::makeConst(11 + I * 11, TRI.PointerSize));
    CallBlock.Ops.push_back(Store);
  }

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = reg(30, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  CallBlock.Ops.push_back(Call);

  const std::map<va_t, std::string> Names{{Callee, "cdecl_callee"}};
  std::map<va_t, int> RegArity{{Callee, 0}};
  std::map<va_t, int> TotalArity{{Callee, 3}};
  recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 3u);
  EXPECT_EQ(Func.CallInfos[0].Args[0].ConstVal, 11u);
  EXPECT_EQ(Func.CallInfos[0].Args[1].ConstVal, 22u);
  EXPECT_EQ(Func.CallInfos[0].Args[2].ConstVal, 33u);
}

TEST(MedABIPass, X86CdeclSparseStackArgumentsKeepTheirBankAndOrder) {
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (bool WithFP : {false, true})
      for (bool MissingMiddle : {false, true})
        for (bool KnownArity : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << int(Format) << ':' << WithFP << ':' << MissingMiddle
                       << ':' << KnownArity);
          BinaryImage Image;
          Image.Arch = TheArch;
          Image.Format = Format;
          MedFunc Func;
          Func.Entry = 0x1000;
          Func.Blocks.resize(1);
          MedBlock &Block = Func.Blocks.front();
          Block.Id = 0;
          const MedVar EntrySP = reg(10, 0, 4, TRI.StackPointer, TheArch);
          addLiveIn(Block, EntrySP);
          const MedVar CallSP = temp(20, 0, 4, TheArch);
          Block.Ops.push_back(
              binary(NdOp::INT_SUB, CallSP, EntrySP, MedVar::makeConst(12, 4)));
          Block.Ops.push_back(unary(
              NdOp::COPY, reg(10, 1, 4, TRI.StackPointer, TheArch), CallSP));
          const MedVar FPValue = reg(40, 1, 8, x86reg::XMM0, TheArch);
          if (WithFP)
            Block.Ops.push_back(unary(
                NdOp::COPY, FPValue, MedVar::makeConst(0x3ff0000000000000, 8)));
          for (int I = 0; I != 3; ++I) {
            if (MissingMiddle && I == 1)
              continue;
            const MedVar Address = temp(21 + I, 0, 4, TheArch);
            Block.Ops.push_back(binary(NdOp::INT_ADD, Address, CallSP,
                                       MedVar::makeConst(I * 4, 4)));
            Block.Ops.push_back(binary(NdOp::STORE, {}, Address,
                                       MedVar::makeConst(11 + I * 11, 4)));
          }
          MedOp Call;
          Call.Opcode = NdOp::CALL;
          Call.Output = reg(30, 0, 4, TRI.IntReturnReg, TheArch);
          Call.addInput(MedVar::makeConst(Callee, 4));
          Block.Ops.push_back(Call);
          std::map<va_t, int> RegArity{{Callee, 0}};
          std::map<va_t, int> TotalArity;
          if (KnownArity)
            TotalArity.emplace(Callee, 3);
          const std::map<va_t, int> FPArity{{Callee, WithFP ? 1 : 0}};
          recoverCallAbi(Func, TheArch, {{Callee, "cdecl_sparse_callee"}},
                         &Image, &RegArity, &TotalArity, &FPArity);

          ASSERT_EQ(Func.CallInfos.size(), 1u);
          const MedCallInfo &Info = Func.CallInfos.front();
          // With no fixed signature, the first stack gap still ends recovery.
          const bool Complete = KnownArity || !MissingMiddle;
          const size_t StackStart = WithFP ? 1u : 0u;
          ASSERT_EQ(Info.Args.size(), StackStart + (Complete ? 3u : 1u));
          EXPECT_EQ(Info.IntegerRegisterArgCount, 0);
          EXPECT_EQ(Info.FloatingRegisterArgCount, WithFP ? 1 : 0);
          EXPECT_EQ(Info.StackArgumentSlotBytes, 4);
          EXPECT_EQ(Info.StackArgumentOffsets,
                    Complete ? (std::vector<int64_t>{0, 4, 8})
                             : (std::vector<int64_t>{0}));
          if (WithFP)
            EXPECT_EQ(Info.Args.front(), FPValue);
          EXPECT_EQ(Info.Args[StackStart], MedVar::makeConst(11, 4));
          if (Complete) {
            if (MissingMiddle) {
              EXPECT_EQ(Info.Args[StackStart + 1].Kind, MedVar::Unspecified);
              EXPECT_EQ(Info.Args[StackStart + 1].Size, 4);
              EXPECT_EQ(Info.Args[StackStart + 1].TheArch, TheArch);
            } else {
              EXPECT_EQ(Info.Args[StackStart + 1], MedVar::makeConst(22, 4));
            }
            EXPECT_EQ(Info.Args[StackStart + 2], MedVar::makeConst(33, 4));
          }
        }
}

TEST(MedABIPass, AVariadicJoinNeedsBothStackWordsOnEachPath) {
  enum Setup {
    Both,
    CommonFirst,
    InheritedSecond,
    PartlyOverwritten,
    InteriorByte,
    ByteOnSecondEdge,
    ReplacedWord,
    UnspecifiedByte,
    NoInitialWord,
    CrossesEnd,
    LaterLocal,
    CallBeforeFirst,
    MissingFirst,
    NarrowFirst,
    ShortFirstOnBoth,
    Scratch,
    UnspecifiedFirst,
    EntrySP,
    MissingSecond,
    ReusedFirst,
    ReusedSecond,
    OtherCall,
    IndependentEntry,
    Tail,
    Declared,
    OutsideImage
  };
  for (Setup Mode : {Both,
                     CommonFirst,
                     InheritedSecond,
                     PartlyOverwritten,
                     InteriorByte,
                     ByteOnSecondEdge,
                     ReplacedWord,
                     UnspecifiedByte,
                     NoInitialWord,
                     CrossesEnd,
                     LaterLocal,
                     CallBeforeFirst,
                     MissingFirst,
                     NarrowFirst,
                     ShortFirstOnBoth,
                     Scratch,
                     UnspecifiedFirst,
                     EntrySP,
                     MissingSecond,
                     ReusedFirst,
                     ReusedSecond,
                     OtherCall,
                     IndependentEntry,
                     Tail,
                     Declared,
                     OutsideImage}) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C(Arch::X64);
    const auto Layout = C.TRI.integerArgumentLayout(BinaryFormat::COFF);
    const auto Frame = C.setSP(NdOp::INT_SUB, C.EntrySP,
                               C.constant(Mode == EntrySP ? 40 : 56));
    const auto First =
        C.arithmetic(NdOp::INT_ADD, Frame, C.constant(Layout.CallStackBase));
    const auto Second =
        C.arithmetic(NdOp::INT_ADD, First, C.constant(Layout.SlotBytes));
    const bool BytePatch = Mode == InteriorByte || Mode == ByteOnSecondEdge ||
                           Mode == ReplacedWord || Mode == UnspecifiedByte ||
                           Mode == NoInitialWord || Mode == CrossesEnd ||
                           Mode == LaterLocal;
    const bool Inherited = Mode == InheritedSecond || BytePatch ||
                           Mode == PartlyOverwritten || Mode == CallBeforeFirst;
    if (Inherited && Mode != NoInitialWord)
      C.store(Second, 31);
    MedVar Interior;
    if (BytePatch)
      Interior = C.arithmetic(NdOp::INT_ADD, Second, C.constant(5));
    C.F.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      C.F.Blocks[I].Id = I;
      C.F.Blocks[I].StartAddr = C.F.Entry + I * 16;
    }
    C.F.Blocks[0].Succs = {1, 2};
    C.block().Preds = {1, 2};
    for (int I : {1, 2}) {
      auto &Path = C.F.Blocks[I];
      Path.Preds = {0};
      Path.Succs = {3};
      auto Other = [&] {
        MedOp Earlier;
        Earlier.Opcode = NdOp::CALL;
        Earlier.addInput(C.constant(0x3000));
        Path.Ops.push_back(Earlier);
      };
      if (Mode == CallBeforeFirst && I == 2)
        Other();
      auto Store = [&](MedVar Address, MedVar Value) {
        MedOp Op;
        Op.Opcode = NdOp::STORE;
        Op.addInput(Address);
        Op.addInput(Value);
        Path.Ops.push_back(Op);
      };
      if (I == 1 || Mode != MissingFirst) {
        auto Value = C.constant(Mode == CommonFirst ? 11 : 10 + I);
        if (Mode == ShortFirstOnBoth || (Mode == NarrowFirst && I == 2))
          Value.Size = 4;
        if (Mode == Scratch && I == 2)
          Value = reg(20, 0, 8, x86reg::RAX, C.A);
        if (Mode == UnspecifiedFirst && I == 1)
          Value = MedVar::makeUnspecified(8, C.A);
        Store(First, Value);
      }
      // Equal bits in two distinct stores do not establish a common address.
      if (Mode == ReplacedWord && I == 2)
        Store(Second, C.constant(31));
      if (I == (Mode == ByteOnSecondEdge ? 2 : 1) ||
          (Mode != MissingSecond && !Inherited)) {
        auto Value = C.constant(20 + I);
        if (Mode == UnspecifiedByte)
          Value = MedVar::makeUnspecified(1, C.A);
        else if (BytePatch)
          Value.Size = Mode == CrossesEnd ? 4 : 1;
        else if (Mode == PartlyOverwritten)
          Value.Size = 4;
        Store(BytePatch ? Interior : Second, Value);
      }
      if (Mode == OtherCall && I == 2)
        Other();
    }
    for (int I = 0; I < int(Layout.Registers.size()); ++I)
      C.block().Ops.push_back(unary(NdOp::COPY,
                                    reg(30 + I, 1, 8, Layout.Registers[I], C.A),
                                    C.constant(100 + I)));
    if (Mode == IndependentEntry)
      C.F.ModuleAnalysisRoots.insert(C.block().StartAddr);
    const auto Site = C.block().Ops.size();
    C.call();
    C.block().Ops.back().IsTailCall = Mode == Tail;
    if (Mode == Declared) {
      auto Hint = std::make_shared<SourceCallTypeHint>();
      Hint->TargetAddress = C.Callee;
      C.block().Ops.back().SourceCallHint = std::move(Hint);
    }
    if (Mode == ReusedFirst || Mode == ReusedSecond || Mode == LaterLocal)
      C.block().Ops.push_back(unary(NdOp::LOAD, temp(C.NextId++, 0, 8, C.A),
                                    Mode == ReusedFirst ? First : Second));

    BinaryImage Image;
    Image.Arch = C.A;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    if (Mode != OutsideImage) {
      auto &Text = Image.Segments.emplace_back();
      Text.VA = C.Callee;
      Text.Size = 0x100;
      Text.Flags = SegmentFlags::Executable | SegmentFlags::Readable;
    }
    std::map<va_t, int> Registers{{C.Callee, 1}}, Total{{C.Callee, 10}};
    std::map<va_t, bool> Variadic{{C.Callee, true}};
    recoverCallAbi(C.F, C.A, {{C.Callee, "word_sum"}}, &Image, &Registers,
                   &Total, nullptr, nullptr, nullptr, nullptr, &Variadic);
    const auto &Phis = C.block().Phis;
    const bool JoinFirst = Inherited || Mode == Both || Mode == MissingSecond ||
                           Mode == ReusedSecond || Mode == EntrySP;
    const bool JoinSecond =
        Mode == Both || Mode == CommonFirst || Mode == InheritedSecond;
    ASSERT_EQ(Phis.size(), size_t(JoinFirst) + size_t(JoinSecond));
    if (Phis.empty())
      continue;
    const bool Reload = Mode == InteriorByte || Mode == ByteOnSecondEdge;
    const auto *Info = C.F.findCall(C.block().Id, Site + Reload);
    ASSERT_NE(Info, nullptr);
    const auto &Args = Info->Args;
    ASSERT_EQ(Args.size(), (JoinSecond || Reload) ? 6u : 5u);
    if (Reload) {
      const auto &Read = C.block().Ops[Site];
      ASSERT_EQ(Read.Opcode, NdOp::LOAD);
      ASSERT_EQ(Read.NumInputs, 1);
      EXPECT_EQ(Read.Inputs[0], Second);
      EXPECT_EQ(Read.Output.Size, Layout.SlotBytes);
      EXPECT_EQ(Args[5], Read.Output);
    }
    if (Mode == CommonFirst)
      EXPECT_EQ(Args[4], C.constant(11));
    for (size_t I = 0; I < Phis.size(); ++I) {
      const auto &Phi = Phis[I];
      const bool IsFirst = JoinFirst && I == 0;
      EXPECT_EQ(Phi.Output, Args[IsFirst ? 4 : 5]);
      EXPECT_EQ(Phi.Output.Size, 8);
      ASSERT_EQ(Phi.Args.size(), 2u);
      for (const auto &[Pred, Value] : Phi.Args) {
        const bool FromEntry = !IsFirst && Mode == InheritedSecond && Pred == 2;
        EXPECT_EQ(Value,
                  C.constant(FromEntry ? 31 : (IsFirst ? 10 : 20) + Pred));
      }
    }
  }
}

TEST(MedABIPass, AStoreAtTheJoinCanPatchDistinctStackWords) {
  enum Setup {
    Distinct,
    Equal,
    Twice,
    Replaced,
    Overlap,
    Missing,
    Short,
    Unknown,
    Crosses,
    Reused
  };
  for (Setup Mode : {Distinct, Equal, Twice, Replaced, Overlap, Missing, Short,
                     Unknown, Crosses, Reused}) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C(Arch::X64);
    const auto Layout = C.TRI.integerArgumentLayout(BinaryFormat::COFF);
    auto Frame = C.setSP(NdOp::INT_SUB, C.EntrySP, C.constant(56));
    const auto Second = Layout.CallStackBase + Layout.SlotBytes;
    C.F.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      C.F.Blocks[I].Id = I;
      C.F.Blocks[I].StartAddr = C.F.Entry + I * 16;
    }
    C.F.Blocks[0].Succs = {1, 2};
    C.block().Preds = {1, 2};
    for (int I : {1, 2}) {
      auto &Path = C.F.Blocks[I];
      Path.Preds = {0};
      Path.Succs = {3};
      if (Mode == Missing && I == 2)
        continue;
      // These two addresses are available only on their respective edges.
      const auto Address = temp(C.NextId++, 0, Layout.SlotBytes, C.A);
      Path.Ops.push_back(
          binary(NdOp::INT_ADD, Address, Frame, C.constant(Second)));
      auto Value = C.constant(Mode == Equal ? 31 : 20 + I);
      if (Mode == Short && I == 1)
        Value.Size = 4;
      if (Mode == Unknown && I == 2)
        Value = MedVar::makeUnspecified(Layout.SlotBytes, C.A);
      MedOp Save;
      Save.Opcode = NdOp::STORE;
      Save.addInput(Address);
      Save.addInput(Value);
      Path.Ops.push_back(Save);
    }
    if (Mode == Twice) {
      C.store(C.arithmetic(NdOp::INT_ADD, Frame, C.constant(Second + 2)),
              0xb5c6);
      C.block().Ops.back().Inputs[1].Size = 2;
    }
    const auto Inside =
        C.arithmetic(NdOp::INT_ADD, Frame, C.constant(Second + 3));
    C.store(Inside, Mode == Replaced ? 0xb2 : 0xa1b2);
    C.block().Ops.back().Inputs[1].Size = Mode == Crosses    ? 8
                                          : Mode == Replaced ? 1
                                                             : 2;
    if (Mode == Replaced || Mode == Overlap) {
      C.store(C.arithmetic(NdOp::INT_ADD, Frame, C.constant(Second)), 41);
      C.block().Ops.back().Inputs[1].Size = 4;
    }
    C.store(
        C.arithmetic(NdOp::INT_ADD, Frame, C.constant(Layout.CallStackBase)),
        17);
    for (int I = 0; I < int(Layout.Registers.size()); ++I)
      C.block().Ops.push_back(unary(NdOp::COPY,
                                    reg(30 + I, 1, 8, Layout.Registers[I], C.A),
                                    C.constant(100 + I)));
    const auto Site = C.block().Ops.size();
    C.call();
    if (Mode == Reused) {
      const auto Address =
          C.arithmetic(NdOp::INT_ADD, Frame, C.constant(Second));
      C.block().Ops.push_back(
          unary(NdOp::LOAD, temp(C.NextId++, 0, 8, C.A), Address));
    }
    BinaryImage Image;
    Image.Arch = C.A;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    auto &Text = Image.Segments.emplace_back();
    Text.VA = C.Callee;
    Text.Size = 0x100;
    Text.Flags = SegmentFlags::Executable | SegmentFlags::Readable;
    std::map<va_t, int> Registers{{C.Callee, 1}}, Total{{C.Callee, 10}};
    std::map<va_t, bool> Variadic{{C.Callee, true}};
    recoverCallAbi(C.F, C.A, {{C.Callee, "word_sum"}}, &Image, &Registers,
                   &Total, nullptr, nullptr, nullptr, nullptr, &Variadic);
    // A PHI of the two initial values would lose the write at the join.
    EXPECT_TRUE(C.block().Phis.empty());
    const bool Reload = Mode == Distinct || Mode == Equal || Mode == Twice;
    if (Mode == Overlap) {
      // The later scalar covers only one byte of the pair. The other
      // still contributes byte four through the ordinary local packing.
      const auto &Ops = C.block().Ops;
      const auto *Call = C.F.findCall(C.block().Id, Ops.size() - 1);
      ASSERT_NE(Call, nullptr);
      ASSERT_EQ(Call->Args.size(), 6u);
      ASSERT_GE(Ops.size(), Site + 3);
      const auto &Merge = Ops[Ops.size() - 2];
      const auto &Shift = Ops[Ops.size() - 3];
      ASSERT_EQ(Merge.Opcode, NdOp::INT_OR);
      EXPECT_EQ(Call->Args.back(), Merge.Output);
      ASSERT_EQ(Shift.Opcode, NdOp::INT_LEFT);
      EXPECT_EQ(Shift.Inputs[1], MedVar::makeConst(32, 4));
      EXPECT_EQ(Merge.Inputs[1], Shift.Output);
      EXPECT_TRUE(llvm::none_of(
          Ops, [](const MedOp &O) { return O.Opcode == NdOp::LOAD; }));
      continue;
    }
    const auto *Info = C.F.findCall(C.block().Id, Site + (Reload ? 2 : 0));
    ASSERT_NE(Info, nullptr);
    ASSERT_EQ(Info->Args.size(), Reload || Mode == Replaced ? 6u : 5u);
    EXPECT_EQ(Info->Args[4], C.constant(17));
    if (Mode == Replaced) {
      auto Word = C.constant(41);
      Word.Size = 4;
      EXPECT_EQ(Info->Args[5], Word);
    }
    if (!Reload)
      continue;
    const auto &Base = C.block().Ops[Site];
    const auto &Read = C.block().Ops[Site + 1];
    ASSERT_EQ(Base.Opcode, NdOp::INT_SUB);
    ASSERT_EQ(Base.NumInputs, 2);
    EXPECT_EQ(Base.Inputs[0], Inside);
    EXPECT_EQ(Base.Inputs[1],
              MedVar::makeConst(3, Layout.SlotBytes,
                                ConstantAddressProvenance::Scalar));
    ASSERT_EQ(Read.Opcode, NdOp::LOAD);
    ASSERT_EQ(Read.NumInputs, 1);
    EXPECT_EQ(Read.Inputs[0], Base.Output);
    EXPECT_EQ(Read.Output.Size, Layout.SlotBytes);
    EXPECT_EQ(Info->Args[5], Read.Output);
  }
}

TEST(MedABIPass, ALocalVariadicCallCanJoinDifferentLengthLists) {
  enum Setup {
    Left,
    Right,
    TwoTrailing,
    JoinedFirst,
    JoinedSecond,
    JoinedPartial,
    JoinedOverlap,
    JoinedOverwrite,
    JoinedRegister,
    JoinedDword,
    JoinedBoth,
    ReplacedNamed,
    JoinedLoad,
    JoinedUnknown,
    JoinedNarrow,
    JoinedScratch,
    Empty,
    SameNamed,
    UnknownNamed,
    OtherSuccessor,
    OtherEntry,
    OutOfWork,
    Narrow,
    EarlierCall,
    UnknownStore,
    Independent,
    Exceptional,
    Scratch,
    Reused,
    SameFirst,
    Gap,
    Unspecified
  };
  for (Setup Mode :
       {Left,           Right,         TwoTrailing,    Empty,
        SameNamed,      UnknownNamed,  OtherSuccessor, OtherEntry,
        OutOfWork,      Narrow,        EarlierCall,    UnknownStore,
        Independent,    Exceptional,   Scratch,        Reused,
        SameFirst,      Gap,           Unspecified,    JoinedFirst,
        JoinedSecond,   JoinedPartial, JoinedOverlap,  JoinedOverwrite,
        JoinedRegister, JoinedDword,   JoinedBoth,     ReplacedNamed,
        JoinedLoad,     JoinedUnknown, JoinedNarrow,   JoinedScratch}) {
    SCOPED_TRACE(Mode);
    CallStackProofCase C(Arch::X64);
    const auto Layout = C.TRI.integerArgumentLayout(BinaryFormat::COFF);
    const auto Frame = C.setSP(NdOp::INT_SUB, C.EntrySP, C.constant(56));
    const auto First =
        C.arithmetic(NdOp::INT_ADD, Frame, C.constant(Layout.CallStackBase));
    const auto Second =
        C.arithmetic(NdOp::INT_ADD, First, C.constant(Layout.SlotBytes));
    const auto Third =
        C.arithmetic(NdOp::INT_ADD, Second, C.constant(Layout.SlotBytes));
    if (Mode == EarlierCall)
      C.call();
    C.F.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      C.F.Blocks[I].Id = I;
      C.F.Blocks[I].StartAddr = C.F.Entry + 16 * I;
      C.F.Blocks[I].EndAddr = C.F.Blocks[I].StartAddr + 16;
    }
    C.F.Blocks[0].Succs = {1, 2};
    C.block().Preds = {1, 2};
    if (Mode == Independent)
      C.F.ModuleAnalysisRoots.insert(C.F.Blocks[2].StartAddr);
    if (Mode == OtherEntry)
      C.F.ModuleAnalysisRoots.insert(C.block().StartAddr);
    if (Mode == OutOfWork) {
      auto &Entry = C.F.Blocks.front().Ops;
      Entry.insert(Entry.end(), limits::kMaxCallSetupStackProofWork, MedOp{});
    }
    if (Mode == Exceptional)
      C.F.Blocks[2].ExceptionalPreds.emplace_back();
    const int Long =
        Mode == Right || Mode == TwoTrailing || Mode == JoinedSecond ? 2 : 1;
    const bool Common = Mode == JoinedFirst || Mode == JoinedSecond ||
                        Mode == JoinedPartial || Mode == JoinedOverlap ||
                        Mode == JoinedOverwrite || Mode == JoinedBoth;
    for (size_t K = 0; K < Layout.Registers.size(); ++K) {
      PhiNode Phi;
      Phi.Output = reg(30 + K, 3, 8, Layout.Registers[K], C.A);
      for (int I : {1, 2}) {
        auto V = reg(30 + K, I, 8, Layout.Registers[K], C.A);
        C.F.Blocks[I].Ops.push_back(
            unary(NdOp::COPY, V, C.constant(100 * I + K)));
        if (!K && Mode == SameNamed)
          V = C.constant(4);
        if (!K && Mode == UnknownNamed && I != Long)
          V = MedVar::makeUnspecified(8, C.A);
        Phi.Args.emplace_back(I, V);
      }
      C.block().Phis.push_back(Phi);
    }
    for (int I : {1, 2}) {
      auto &Path = C.F.Blocks[I];
      Path.Preds = {0};
      Path.Succs = {3};
      if (Mode == OtherSuccessor && I != Long)
        Path.Succs.push_back(1);
      auto Store = [&](MedVar Address, MedVar Value) {
        MedOp Op;
        Op.Opcode = NdOp::STORE;
        Op.addInput(Address);
        Op.addInput(Value);
        Path.Ops.push_back(Op);
      };
      if (Mode == UnknownStore && I != Long)
        Store(reg(20, 0, 8, x86reg::RAX, C.A), C.constant(7));
      if ((!Common && (Mode != Empty || I == Long)) || Mode == JoinedOverlap)
        Store(First, C.constant(Mode == SameFirst ? 11 : 10 + I));
      if (I == Long) {
        auto Value = C.constant(29);
        if (Mode == Scratch)
          Value = reg(20, 0, 8, x86reg::RAX, C.A);
        if (Mode == Unspecified)
          Value = MedVar::makeUnspecified(8, C.A);
        Store(Second, Value);
        if (Mode == TwoTrailing)
          Store(Third, C.constant(31));
      } else if (Mode == Narrow) {
        auto Part = C.constant(7);
        Part.Size = 4;
        Store(Second, Part);
      } else if (Mode == Gap)
        Store(Third, C.constant(17));
    }
    const auto Last = reg(33, 4, 8, Layout.Registers.back(), C.A);
    if (Mode == JoinedRegister || Mode == JoinedBoth)
      C.block().Ops.push_back(unary(NdOp::COPY, Last, C.constant(11)));
    if (Mode == JoinedDword) {
      const auto Dword = reg(33, 5, 4, Layout.Registers.back(), C.A);
      C.block().Ops.push_back(
          unary(NdOp::COPY, Dword, MedVar::makeConst(11, 4)));
      C.block().Ops.push_back(unary(NdOp::INT_ZEXT, Last, Dword));
    }
    if (Mode == ReplacedNamed)
      C.block().Ops.push_back(
          unary(NdOp::COPY, reg(30, 4, 8, Layout.Registers.front(), C.A),
                C.constant(4)));
    if (Mode == JoinedLoad)
      C.block().Ops.push_back(unary(NdOp::LOAD, Last, First));
    if (Mode == JoinedUnknown)
      C.block().Ops.push_back(unary(NdOp::COPY, Last, MedVar{}));
    if (Mode == JoinedNarrow)
      C.block().Ops.push_back(unary(NdOp::COPY,
                                    reg(33, 4, 2, Layout.Registers.back(), C.A),
                                    MedVar::makeConst(11, 2)));
    if (Mode == JoinedScratch)
      C.block().Ops.push_back(
          unary(NdOp::COPY, reg(34, 4, 8, x86reg::RAX, C.A), C.constant(11)));
    if (Common) {
      if (Mode == JoinedOverwrite)
        C.store(First, 9);
      C.store(First, 17);
      if (Mode == JoinedPartial)
        C.block().Ops.back().Inputs[1].Size = 4;
    }
    const auto Index = C.block().Ops.size();
    C.call();
    if (Mode == Reused)
      C.block().Ops.push_back(
          unary(NdOp::LOAD, temp(C.NextId++, 0, 8, C.A), Second));
    BinaryImage Image;
    Image.Arch = C.A;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    auto &Text = Image.Segments.emplace_back();
    Text.VA = C.Callee;
    Text.Size = 0x100;
    Text.Flags = SegmentFlags::Executable | SegmentFlags::Readable;
    std::map<va_t, int> Registers{{C.Callee, 1}}, Total{{C.Callee, 10}};
    std::map<va_t, bool> Variadic{{C.Callee, true}};
    recoverCallAbi(C.F, C.A, {{C.Callee, "word_sum"}}, &Image, &Registers,
                   &Total, nullptr, nullptr, nullptr, nullptr, &Variadic);
    const auto *Info = C.F.findCall(C.block().Id, Index);
    ASSERT_NE(Info, nullptr);
    if (Mode != Left && Mode != Right && Mode != SameFirst &&
        Mode != JoinedFirst && Mode != JoinedSecond && Mode != JoinedRegister &&
        Mode != JoinedDword && Mode != JoinedBoth && Mode != TwoTrailing) {
      EXPECT_LE(Info->Args.size(), 5u);
      continue;
    }
    ASSERT_EQ(Info->Args.size(), Mode == TwoTrailing ? 7u : 6u);
    if (Common) {
      ASSERT_TRUE(Info->Args[4].isConst());
      EXPECT_EQ(Info->Args[4].ConstVal, 17u);
    }
    for (size_t K = 5; K < Info->Args.size(); ++K) {
      const auto &Phis = C.block().Phis;
      const auto Joined = llvm::find_if(Phis, [&](const PhiNode &Phi) {
        return Phi.Output == Info->Args[K];
      });
      ASSERT_NE(Joined, Phis.end());
      ASSERT_EQ(Joined->Args.size(), 2u);
      for (const auto &[Pred, Value] : Joined->Args) {
        ASSERT_TRUE(Value.isConst());
        EXPECT_EQ(Value.Size, Layout.SlotBytes);
        const uint64_t Word = K == 5 ? 29 : 31;
        EXPECT_EQ(Value.ConstVal, Pred == Long ? Word : 0u);
      }
    }
  }
}

TEST(MedABIPass, SplitStackArgumentSetupRequiresEveryIncomingPath) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (unsigned Mode = 0; Mode != 26; ++Mode) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(Mode);
        const auto &TRI = getTargetRegInfo(A);
        const auto Layout = TRI.integerArgumentLayout(Format);
        const auto Word = TRI.PointerSize;
        const int RegisterCount = A == Arch::X86 ? 0 : Layout.Registers.size();
        constexpr va_t Target = 0x2000;
        MedFunc F;
        F.Entry = 0x1000;
        F.Name = "split_outgoing_setup";
        F.Blocks.resize(Mode >= 18 ? 6 : 4);
        for (int I = 0; I < int(F.Blocks.size()); ++I) {
          F.Blocks[I].Id = I;
          F.Blocks[I].StartAddr = F.Entry + I * 16;
          F.Blocks[I].EndAddr = F.Entry + (I + 1) * 16;
        }
        F.Blocks[0].Succs = {1, 2};
        F.Blocks[1].Preds = F.Blocks[2].Preds = {0};
        F.Blocks[1].Succs = F.Blocks[2].Succs = {3};
        F.Blocks[3].Preds = {1, 2};
        auto &Entry = F.Blocks[0];
        const auto SP = reg(10, 0, Word, TRI.StackPointer, A);
        addLiveIn(Entry, SP);
        const auto Slot = temp(20, 1, Word, A);
        Entry.Ops.push_back(
            binary(NdOp::INT_ADD, Slot, SP,
                   MedVar::makeConst(Layout.CallStackBase, Word)));
        for (int I = 0; I < RegisterCount; ++I)
          Entry.Ops.push_back(
              unary(NdOp::COPY, reg(30 + I, 1, Word, Layout.Registers[I], A),
                    MedVar::makeConst(100 + I, Word)));
        auto Store = [&](int Block, MedVar Address, MedVar Value) {
          MedOp Op;
          Op.Opcode = NdOp::STORE;
          Op.addInput(Address);
          Op.addInput(Value);
          F.Blocks[Block].Ops.push_back(Op);
        };
        const auto Value =
            MedVar::makeConst(91, Word, ConstantAddressProvenance::Scalar);
        if (Mode >= 18) {
          F.Blocks[0].Succs = {2, 4, 5};
          F.Blocks[1].Preds = {4, 5};
          for (int B : {4, 5}) {
            F.Blocks[B].Preds = {0};
            F.Blocks[B].Succs = {1};
          }
          Store(4, Slot, Value);
          if (Mode != 19 && Mode != 25)
            Store(5, Slot, MedVar::makeConst(92, Mode == 21 ? 1 : Word));
          Store(2, Slot, MedVar::makeConst(93, Word));
          if (Mode == 20) {
            MedOp Opaque;
            Opaque.Opcode = NdOp::CALL;
            Opaque.addInput(MedVar::makeConst(0x3000, Word));
            F.Blocks[1].Ops.push_back(Opaque);
          }
          if (Mode == 22)
            F.ModuleAnalysisRoots.insert(F.Blocks[1].StartAddr);
          if (Mode == 23)
            Store(3, Slot, MedVar::makeConst(94, Word));
          if (Mode == 25) {
            F.Blocks[5].Preds = {1};
            F.Blocks[0].Succs.pop_back();
            F.Blocks[1].Succs.push_back(5);
          }
        } else if (Mode == 1 || Mode == 2 || Mode == 3 || Mode == 9 ||
                   Mode >= 12) {
          Store(1, Slot, Value);
          if (Mode != 3) {
            auto Other = Value;
            if (Mode == 2 || Mode >= 12)
              ++Other.ConstVal;
            if (Mode == 12)
              Other.Size = 1;
            if (Mode == 9)
              Other.Provenance = ConstantAddressProvenance::DataAddress;
            Store(2, Slot, Other);
          }
        } else {
          Store(0, Slot, Value);
        }
        if (Mode == 4) {
          const auto Interior = temp(21, 1, Word, A);
          F.Blocks[2].Ops.push_back(binary(NdOp::INT_ADD, Interior, Slot,
                                           MedVar::makeConst(1, Word)));
          Store(2, Interior, MedVar::makeConst(0, 1));
        }
        if (Mode == 5) {
          MedOp Opaque;
          Opaque.Opcode = NdOp::CALL;
          Opaque.addInput(MedVar::makeConst(0x3000, Word));
          F.Blocks[2].Ops.push_back(Opaque);
        }
        if (Mode == 6)
          F.ModuleAnalysisRoots.insert(F.Blocks[3].StartAddr);
        if (Mode == 10)
          F.ModuleAnalysisRoots.insert(F.Blocks[1].StartAddr + 1);
        if (Mode == 7) {
          ExceptionalEdge Edge;
          Edge.BlockId = 0;
          F.Blocks[3].ExceptionalPreds.push_back(Edge);
        }
        if (Mode == 8)
          Store(2, reg(90, 0, Word, TRI.IntReturnReg, A), Value);
        if (Mode == 13)
          F.Blocks[3].Preds.push_back(1);
        if (Mode == 14)
          F.Blocks[2].Succs.clear();
        // The proof walks backwards. Work after the store exhausts its
        // budget before it can see that edge's value. On ARM the one fixed
        // stack word ends the walk, so earlier work must not hide the join.
        if (Mode == 15 || Mode == 24) {
          auto &Ops = F.Blocks[Mode == 15 ? 1 : 5].Ops;
          Ops.insert(Ops.end(), limits::kMaxCallSetupStackProofWork, MedOp{});
        }
        if (A == Arch::ARM && (Mode == 2 || Mode == 18)) {
          auto &Ops = F.Blocks[Mode == 2 ? 1 : 5].Ops;
          Ops.insert(Ops.begin(), limits::kMaxCallSetupStackProofWork, MedOp{});
        }
        MedOp Call;
        Call.Opcode = NdOp::CALL;
        if (Mode == 16) {
          auto Hint = std::make_shared<SourceCallTypeHint>();
          Hint->TargetAddress = Target;
          Call.SourceCallHint = std::move(Hint);
        }
        // Implicit definitions need not appear in an operand. Their ids
        // still share the namespace of the synthetic stack-argument PHIs.
        constexpr int ClobberId = 1000;
        if (Mode == 18) {
          Call.CallSiteId = 1;
          F.CallClobbers.push_back(
              {reg(ClobberId, 0, 4, TRI.IntReturnReg, A), Call.CallSiteId});
        }
        Call.IsTailCall = Mode == 17;
        Call.addInput(MedVar::makeConst(Target, Word));
        F.Blocks[3].Ops.push_back(Call);
        if (Mode == 11)
          std::swap(F.Blocks[0], F.Blocks[1]);
        BinaryImage Image;
        Image.Arch = A;
        Image.Bits = Word == 4 ? Bitness::Bits32 : Bitness::Bits64;
        Image.Format = Format;
        const std::map<va_t, std::string> Names{{Target, "stack_consumer"}};
        std::map<va_t, int> RegArity{{Target, RegisterCount}};
        std::map<va_t, int> TotalArity{{Target, RegisterCount + 1}};
        recoverCallAbi(F, A, Names, &Image, &RegArity, &TotalArity);
        const auto CI = std::find_if(
            F.CallInfos.begin(), F.CallInfos.end(),
            [&](const MedCallInfo &Info) { return Info.TargetAddr == Target; });
        ASSERT_NE(CI, F.CallInfos.end());
        const bool Recovered = CI->Args.size() > size_t(RegisterCount) &&
                               CI->Args[RegisterCount].isConst() &&
                               CI->Args[RegisterCount].ConstVal == 91 &&
                               CI->Args[RegisterCount].Size == Word;
        EXPECT_EQ(Recovered, Mode <= 1 || Mode == 11);
        // An ARM sibling call uses the restored entry stack. As for a
        // regular call, both complete stores reach its first stack word.
        const bool ArmTailJoin = Mode == 17 && A == Arch::ARM;
        if ((Mode >= 12 && Mode != 18 && !ArmTailJoin) ||
            (Mode >= 3 && Mode <= 10 && Mode != 9))
          EXPECT_TRUE(F.Blocks[3].Phis.empty());
        if (Mode == 23) {
          ASSERT_GT(CI->Args.size(), size_t(RegisterCount));
          EXPECT_TRUE(CI->Args[RegisterCount].isConst());
          EXPECT_EQ(CI->Args[RegisterCount].ConstVal, 94u);
        }
        const bool JoinsStackWords =
            A == Arch::ARM || (A == Arch::X64 && Format == BinaryFormat::COFF);
        if (Mode == 18 && JoinsStackWords) {
          ASSERT_GT(CI->Args.size(), size_t(RegisterCount));
          ASSERT_EQ(F.Blocks[1].Phis.size(), 1u);
          ASSERT_EQ(F.Blocks[3].Phis.size(), 1u);
          const auto &Inner = F.Blocks[1].Phis.front();
          const auto &Outer = F.Blocks[3].Phis.front();
          EXPECT_GT(Inner.Output.Id, ClobberId);
          EXPECT_GT(Outer.Output.Id, ClobberId);
          ASSERT_EQ(Inner.Args.size(), 2u);
          ASSERT_EQ(Outer.Args.size(), 2u);
          EXPECT_EQ(Inner.Args.front().second, Value);
          EXPECT_EQ(Inner.Args.back().second.ConstVal, 92u);
          EXPECT_EQ(Outer.Output, CI->Args[RegisterCount]);
          EXPECT_EQ(Outer.Args.front().second, Inner.Output);
          EXPECT_EQ(Outer.Args.back().second.ConstVal, 93u);
        }
        if ((JoinsStackWords && (Mode == 2 || Mode == 9)) || ArmTailJoin) {
          ASSERT_EQ(F.Blocks[3].Phis.size(), 1u);
          ASSERT_GT(CI->Args.size(), size_t(RegisterCount));
          const auto &Join = F.Blocks[3];
          const auto Phi = std::find_if(
              Join.Phis.begin(), Join.Phis.end(), [&](const PhiNode &Node) {
                return Node.Output == CI->Args[RegisterCount];
              });
          ASSERT_NE(Phi, Join.Phis.end());
          ASSERT_EQ(Phi->Args.size(), 2u);
          EXPECT_EQ(Phi->Args[0].first, 1);
          EXPECT_EQ(Phi->Args[0].second, Value);
          EXPECT_EQ(Phi->Args[1].first, 2);
          EXPECT_TRUE(Phi->Args[1].second.isConst());
          EXPECT_EQ(Phi->Args[1].second.Size, Word);
          EXPECT_EQ(Phi->Args[1].second.ConstVal, Mode == 9 ? 91u : 92u);
          EXPECT_EQ(Phi->Args[1].second.Provenance,
                    Mode == 9 ? ConstantAddressProvenance::DataAddress
                              : ConstantAddressProvenance::Scalar);
        }
      }
}

TEST(MedABIPass, X86CdeclRejectsConflictingPredecessorStackOffsets) {
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "conflicting_cross_block_cdecl_address";
  Func.Blocks.resize(4);

  MedBlock &Entry = Func.Blocks[0];
  Entry.Id = 0;
  Entry.Succs = {1, 2};
  const MedVar EntrySP = reg(10, 0, TRI.PointerSize, TRI.StackPointer, TheArch);
  addLiveIn(Entry, EntrySP);
  const MedVar Slot0 = temp(20, 0, TRI.PointerSize, TheArch);
  const MedVar Slot1 = temp(21, 0, TRI.PointerSize, TheArch);
  Entry.Ops.push_back(unary(NdOp::COPY, Slot0, EntrySP));
  Entry.Ops.push_back(
      binary(NdOp::INT_ADD, Slot1, EntrySP,
             MedVar::makeConst(TRI.PointerSize, TRI.PointerSize)));

  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  Func.Blocks[1].Succs = {3};
  Func.Blocks[2].Id = 2;
  Func.Blocks[2].Preds = {0};
  Func.Blocks[2].Succs = {3};

  MedBlock &CallBlock = Func.Blocks[3];
  CallBlock.Id = 3;
  CallBlock.Preds = {1, 2};
  const MedVar MergedAddress = temp(22, 0, TRI.PointerSize, TheArch);
  CallBlock.Phis.push_back({MergedAddress, {{1, Slot0}, {2, Slot1}}});

  MedOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(MergedAddress);
  Store.addInput(MedVar::makeConst(42, TRI.PointerSize));
  CallBlock.Ops.push_back(Store);

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = reg(30, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  CallBlock.Ops.push_back(Call);

  const std::map<va_t, std::string> Names{{Callee, "cdecl_callee"}};
  std::map<va_t, int> RegArity{{Callee, 0}};
  std::map<va_t, int> TotalArity{{Callee, 1}};
  recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 1u);
  EXPECT_EQ(Func.CallInfos[0].Args[0].Kind, MedVar::Unspecified);
  EXPECT_EQ(Func.CallInfos[0].Args[0].Size, TRI.PointerSize);
  EXPECT_EQ(Func.CallInfos[0].Args[0].TheArch, TheArch);
}

TEST(MedABIPass, X86CdeclRecoversLoopCarriedCallSpRelativeSlots) {
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "loop_carried_cdecl_arguments";
  Func.Blocks.resize(3);

  MedBlock &Entry = Func.Blocks[0];
  Entry.Id = 0;
  Entry.Succs = {1};
  const MedVar EntrySP = reg(10, 0, TRI.PointerSize, TRI.StackPointer, TheArch);
  addLiveIn(Entry, EntrySP);

  const MedVar LoopSP = reg(10, 1, TRI.PointerSize, TRI.StackPointer, TheArch);
  const MedVar CalleePoppedSP =
      reg(10, 2, TRI.PointerSize, TRI.StackPointer, TheArch);
  const MedVar RestoredSP =
      reg(10, 3, TRI.PointerSize, TRI.StackPointer, TheArch);

  MedBlock &Header = Func.Blocks[1];
  Header.Id = 1;
  Header.Preds = {0, 2};
  Header.Succs = {2};
  Header.Phis.push_back({LoopSP, {{0, EntrySP}, {2, RestoredSP}}});

  MedBlock &CallBlock = Func.Blocks[2];
  CallBlock.Id = 2;
  CallBlock.Preds = {1};
  CallBlock.Succs = {1};

  const MedVar Slot1Raw = temp(20, 0, TRI.PointerSize, TheArch);
  const MedVar Slot1Address = temp(21, 0, 8, TheArch);
  CallBlock.Ops.push_back(
      binary(NdOp::INT_ADD, Slot1Raw, LoopSP,
             MedVar::makeConst(TRI.PointerSize, TRI.PointerSize)));
  CallBlock.Ops.push_back(unary(NdOp::INT_ZEXT, Slot1Address, Slot1Raw));

  MedOp StoreArg1;
  StoreArg1.Opcode = NdOp::STORE;
  StoreArg1.addInput(Slot1Address);
  StoreArg1.addInput(MedVar::makeConst(22, TRI.PointerSize));
  CallBlock.Ops.push_back(StoreArg1);

  MedOp StoreArg0;
  StoreArg0.Opcode = NdOp::STORE;
  StoreArg0.addInput(LoopSP);
  StoreArg0.addInput(MedVar::makeConst(11, TRI.PointerSize));
  CallBlock.Ops.push_back(StoreArg0);

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = reg(30, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  CallBlock.Ops.push_back(Call);

  CallBlock.Ops.push_back(
      binary(NdOp::INT_ADD, CalleePoppedSP, LoopSP,
             MedVar::makeConst(TRI.PointerSize, TRI.PointerSize)));
  CallBlock.Ops.push_back(
      binary(NdOp::INT_SUB, RestoredSP, CalleePoppedSP,
             MedVar::makeConst(TRI.PointerSize, TRI.PointerSize)));

  const std::map<va_t, std::string> Names{{Callee, "cdecl_callee"}};
  std::map<va_t, int> RegArity{{Callee, 0}};
  std::map<va_t, int> TotalArity{{Callee, 2}};
  recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 2u);
  EXPECT_EQ(Func.CallInfos[0].Args[0].ConstVal, 11u);
  EXPECT_EQ(Func.CallInfos[0].Args[1].ConstVal, 22u);
}

TEST(MedABIPass, DarwinVariadicTargetSurvivesFrameLocalLeafCall) {
  constexpr Arch A = Arch::AArch64;
  const auto &TRI = getTargetRegInfo(A);
  MedFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(1);
  auto &B = F.Blocks[0];
  B.Id = 0;
  B.StartAddr = F.Entry;
  const auto SP = reg(10, 0, 8, TRI.StackPointer, A);
  const auto CallSP = reg(10, 1, 8, TRI.StackPointer, A);
  addLiveIn(B, SP);
  B.Ops.push_back(binary(NdOp::INT_SUB, CallSP, SP, MedVar::makeConst(64, 4)));
  const auto Slot = temp(20, 0, 8, A);
  B.Ops.push_back(
      binary(NdOp::INT_ADD, Slot, CallSP, MedVar::makeConst(48, 8)));
  MedOp Spill;
  Spill.Opcode = NdOp::STORE;
  Spill.addInput(Slot);
  Spill.addInput(MedVar::makeConst(0x3000, 8));
  B.Ops.push_back(Spill);
  MedOp First;
  First.Opcode = NdOp::CALL;
  First.addInput(MedVar::makeConst(0x2000, 8));
  B.Ops.push_back(First);
  B.Ops.push_back(unary(NdOp::COPY, reg(30, 1, 16, TRI.FPParamRegs[0], A),
                        MedVar::makeConst(7, 16)));
  const auto Target = temp(21, 0, 8, A);
  B.Ops.push_back(unary(NdOp::LOAD, Target, Slot));
  B.Ops.push_back(unary(NdOp::COPY, reg(1, 1, 8, TRI.IntParamRegs[0], A),
                        MedVar::makeConst(1, 8)));
  MedOp Arg = Spill;
  Arg.Inputs[0] = CallSP;
  Arg.Inputs[1] = MedVar::makeConst(42, 8);
  B.Ops.push_back(Arg);
  MedOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.addInput(Target);
  B.Ops.push_back(Call);
  BinaryImage Img;
  Img.Arch = A;
  Img.Format = BinaryFormat::MachO;
  std::map<va_t, int> Arity{{0x2000, 0}, {0x3000, 1}};
  std::map<va_t, bool> Variadic{{0x3000, true}};
  MedFunc Leaf;
  Leaf.Entry = 0x2000;
  Leaf.Blocks.resize(1);
  Leaf.Blocks[0].StartAddr = Leaf.Entry;
  addLiveIn(Leaf.Blocks[0], SP);
  Leaf.Blocks[0].Ops.push_back(
      binary(NdOp::INT_SUB, CallSP, SP, MedVar::makeConst(16, 8)));
  MedOp Local = Spill;
  Local.Inputs[0] = CallSP;
  Leaf.Blocks[0].Ops.push_back(Local);
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Leaf.Blocks[0].Ops.push_back(Return);
  const auto Leaves = findFrameLocalLeafCallees({Leaf}, A);
  ASSERT_EQ(Leaves.count(Leaf.Entry), 1u);
  for (unsigned Mode = 0; Mode < 5; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Probe = F;
    auto &Ops = Probe.Blocks[0].Ops;
    if (Mode == 2)
      Ops[4].Inputs[0] = MedVar::makeConst(0x4000, 8);
    if (Mode == 3)
      Ops[2].Inputs[1] = MedVar::makeConst(static_cast<uint64_t>(-16), 8);
    if (Mode == 4) {
      MedOp Partial = Spill;
      Partial.Inputs[1] = MedVar::makeConst(0, 1);
      Ops.insert(Ops.begin() + 5, Partial);
    }
    recoverCallAbi(Probe, A, {}, &Img, &Arity, nullptr, nullptr, nullptr,
                   nullptr, nullptr, &Variadic, nullptr,
                   Mode == 1 ? nullptr : &Leaves);
    ASSERT_EQ(Probe.CallInfos.size(), 2u);
    EXPECT_EQ(Probe.CallInfos.back().VarArgFixedCount, Mode == 0 ? 1 : -1);
    if (Mode == 0) {
      ASSERT_EQ(Probe.CallInfos.back().Args.size(), 2u);
      EXPECT_EQ(Probe.CallInfos.back().Args.back().ConstVal, 42u);
    }
  }
}

TEST(MedABIPass, FrameLocalLeafSummaryRejectsUnprovenWrites) {
  constexpr Arch A = Arch::AArch64;
  const auto &TRI = getTargetRegInfo(A);
  for (unsigned Mode = 0; Mode < 13; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc F;
    F.Entry = 0x2000;
    F.Blocks.resize(1);
    auto &B = F.Blocks[0];
    B.StartAddr = F.Entry;
    const auto SP = reg(10, 0, 8, TRI.StackPointer, A);
    if (Mode != 1)
      addLiveIn(B, SP);
    auto Slot = temp(20, 0, Mode == 2 ? 4 : 8, A);
    B.Ops.push_back(binary(NdOp::INT_SUB, Slot, SP,
                           MedVar::makeConst(Mode == 3 ? 4 : 16, 8)));
    if (Mode == 9)
      B.Ops.back().Inputs[1] = MedVar::makeConst(16, 4);
    if (Mode == 10)
      B.Ops.back().Inputs[1] = MedVar::makeConst(0xFFFFFFFF, 4);
    if (Mode == 11) {
      B.Ops.back().Inputs[1] = MedVar::makeConst(uint64_t{1} << 63, 8);
    }
    MedOp Write;
    Write.Opcode = NdOp::STORE;
    Write.addInput(Mode == 4 ? MedVar::makeConst(0x9000, 8) : Slot);
    Write.addInput(MedVar::makeConst(42, 8));
    if (Mode == 5)
      Write.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    if (Mode == 6)
      Write.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
    B.Ops.push_back(Write);
    if (Mode == 7 || Mode == 8) {
      MedOp Unknown;
      Unknown.Opcode = Mode == 7 ? NdOp::CALL : NdOp::INTRINSIC;
      Unknown.addInput(MedVar::makeConst(0x4000, 8));
      B.Ops.push_back(Unknown);
    }
    if (Mode != 12) {
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      B.Ops.push_back(Return);
    }
    EXPECT_EQ(findFrameLocalLeafCallees({F}, A).count(F.Entry),
              Mode == 0 || Mode == 9 ? 1u : 0u);
    EXPECT_TRUE(findFrameLocalLeafCallees({F, F}, A).empty());
  }
}

TEST(MedABIPass, FrameLocalLeafSummaryKeepsDefinitionIdentityAndDepth) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    const auto &TRI = getTargetRegInfo(A);
    const auto Size = TRI.PointerSize;
    for (unsigned Mode = 0; Mode < 12; ++Mode) {
      SCOPED_TRACE(testing::Message() << int(A) << ':' << Mode);
      MedFunc F;
      F.Entry = 0x2000;
      F.Blocks.resize(2);
      auto &Entry = F.Blocks[0];
      auto &Body = F.Blocks[1];
      Entry.Id = 0;
      Entry.StartAddr = F.Entry;
      Entry.Succs = {1};
      Body.Id = 1;
      Body.StartAddr = F.Entry + 0x100;
      Body.Preds = {0};
      const auto SP = reg(10, 0, Size, TRI.StackPointer, A);
      addLiveIn(Entry, SP);
      auto Slot = SP;
      // The last store reaches the real entry marker at depth 128. Adding
      // one copy must still exceed the proof's original recursion limit.
      const unsigned Links = Mode == 1 ? 129 : 128;
      for (unsigned I = 0; I < Links; ++I) {
        const auto Next = temp(100 + I, 0, Size, A);
        Body.Ops.push_back(I == 0 ? binary(NdOp::INT_SUB, Next, Slot,
                                           MedVar::makeConst(32, Size))
                                  : unary(NdOp::COPY, Next, Slot));
        Slot = Next;
      }
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(Slot);
      Store.addInput(MedVar::makeConst(42, Size));
      for (unsigned I = 0; I < 256; ++I)
        Body.Ops.push_back(Store);
      if (Mode == 2 || Mode == 3 || Mode == 4) {
        auto &Output = Body.Ops[Links - 1].Output;
        if (Mode == 2)
          Output.Size /= 2;
        if (Mode == 3)
          Output.TheArch = Arch::Unknown;
        if (Mode == 4)
          Output.RenameTag = 1;
      }
      // A definition after the uses must still make their identity
      // ambiguous. Zero-sized operation outputs are not definitions; PHIs
      // retain the existing identity rule even when their size is zero.
      if (Mode == 5 || Mode == 6) {
        auto Duplicate = unary(NdOp::COPY, Slot, SP);
        if (Mode == 6)
          Duplicate.Output.Size = 0;
        Body.Ops.push_back(Duplicate);
      }
      if (Mode == 7 || Mode == 8) {
        PhiNode Phi;
        Phi.Output = Slot;
        if (Mode == 8)
          Phi.Output.Size = 0;
        Phi.Args.emplace_back(0, SP);
        Body.Phis.push_back(Phi);
      }
      if (Mode == 9)
        Body.StartAddr = F.Entry;
      if (Mode == 10)
        Entry.Ops.clear();
      if (Mode == 11)
        Body.Ops[Links - 1].NumInputs = 0;
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Body.Ops.push_back(Return);
      EXPECT_EQ(findFrameLocalLeafCallees({F}, A).count(F.Entry),
                Mode == 0 || Mode == 6 ? 1u : 0u);
    }
  }
}

TEST(MedABIPass, FrameLocalLeafSummaryDoesNotReuseAnotherFunctionOrInvocation) {
  constexpr Arch A = Arch::AArch64;
  const auto &TRI = getTargetRegInfo(A);
  MedFunc F;
  F.Entry = 0x2000;
  F.Blocks.resize(1);
  auto &B = F.Blocks[0];
  B.StartAddr = F.Entry;
  const auto SP = reg(10, 0, 8, TRI.StackPointer, A);
  const auto Slot = temp(20, 0, 8, A);
  addLiveIn(B, SP);
  B.Ops.push_back(binary(NdOp::INT_SUB, Slot, SP, MedVar::makeConst(16, 8)));
  MedOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(Slot);
  Store.addInput(MedVar::makeConst(42, 8));
  B.Ops.push_back(Store);
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  B.Ops.push_back(Return);

  MedFunc Other = F;
  Other.Entry = Other.Blocks[0].StartAddr = 0x3000;
  Other.Blocks[0].Ops[1].Opcode = NdOp::INT_ADD;
  EXPECT_EQ(findFrameLocalLeafCallees({F, Other}, A), std::set<va_t>{F.Entry});
  EXPECT_EQ(findFrameLocalLeafCallees({Other, F}, A), std::set<va_t>{F.Entry});
  B.Ops[1].Opcode = NdOp::INT_ADD;
  EXPECT_TRUE(findFrameLocalLeafCallees({F}, A).empty());
  B.Ops[1].Opcode = NdOp::INT_SUB;
  EXPECT_EQ(findFrameLocalLeafCallees({F}, A), std::set<va_t>{F.Entry});

  // Even a rejected function owns its entry for duplicate detection.
  Other.Entry = Other.Blocks[0].StartAddr = F.Entry;
  EXPECT_TRUE(findFrameLocalLeafCallees({F, Other}, A).empty());
  EXPECT_TRUE(findFrameLocalLeafCallees({Other, F}, A).empty());
}

TEST(MedABIPass, PartialPointerOverwriteDoesNotRemoveAnIndirectCallArgument) {
  // Preserve exact spills and disjoint writes; reject partial overlapping
  // writes and a store too narrow to define the complete pointer load.
  for (unsigned Mode = 0; Mode < 4; ++Mode) {
    SCOPED_TRACE(Mode);
    constexpr Arch A = Arch::AArch64;
    const auto &TRI = getTargetRegInfo(A);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    auto &B = F.Blocks[0];
    B.Id = 0;
    B.StartAddr = F.Entry;
    const MedVar Arg = reg(1, 0, 8, TRI.IntParamRegs[0], A);
    addLiveIn(B, Arg);
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(MedVar::makeConst(0x9000, 8));
    MedVar Stored = Arg;
    if (Mode == 3)
      Stored.Size = 4;
    Store.addInput(Stored);
    B.Ops.push_back(Store);
    if (Mode == 1 || Mode == 2) {
      MedOp Partial = Store;
      Partial.Inputs[0] = MedVar::makeConst(Mode == 1 ? 0x9001 : 0x9010, 8);
      Partial.Inputs[1] = MedVar::makeConst(0x42, 1);
      B.Ops.push_back(Partial);
    }
    const MedVar Target = temp(2, 0, 8, A);
    B.Ops.push_back(unary(NdOp::LOAD, Target, MedVar::makeConst(0x9000, 8)));
    MedOp Call;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.addInput(Target);
    B.Ops.push_back(Call);

    recoverCallAbi(F, A, {});

    ASSERT_EQ(F.CallInfos.size(), 1u);
    EXPECT_EQ(F.CallInfos[0].Args.size(), Mode == 1 || Mode == 3 ? 1u : 0u);
  }
}

// Exercise spill provenance through the ABI consumer, without exposing the
// private address reducer. These are post-fix bit-vector contract tests.
struct SpillAddressCase {
  static constexpr Arch A = Arch::AArch64;
  MedFunc F;
  MedVar Argument;
  MedVar Base;
  int NextId = 100;

  explicit SpillAddressCase(uint16_t AddressSize) {
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    F.Blocks[0].Id = 0;
    F.Blocks[0].StartAddr = F.Entry;
    const auto &TRI = getTargetRegInfo(A);
    Argument = reg(1, 0, 8, TRI.IntParamRegs[0], A);
    // A non-argument live-in keeps address provenance separate from the
    // function pointer argument whose recovery is being tested.
    Base = reg(2, 0, AddressSize, TRI.FramePointer, A);
    addLiveIn(block(), Argument);
    addLiveIn(block(), Base);
  }

  MedBlock &block() { return F.Blocks[0]; }

  MedVar convert(NdOp Opcode, MedVar Input, uint16_t Size) {
    const auto Out = temp(NextId++, 0, Size, A);
    block().Ops.push_back(
        Opcode == NdOp::SUBBYTES
            ? binary(Opcode, Out, Input, MedVar::makeConst(0, 1))
            : unary(Opcode, Out, Input));
    return Out;
  }

  MedVar offset(MedVar Input, uint64_t Value, uint16_t ConstantSize,
                NdOp Opcode = NdOp::INT_ADD) {
    const auto Out = temp(NextId++, 0, Input.Size, A);
    block().Ops.push_back(
        binary(Opcode, Out, Input, MedVar::makeConst(Value, ConstantSize)));
    return Out;
  }

  void store(MedVar Address, MedVar Value) {
    MedOp Op;
    Op.Opcode = NdOp::STORE;
    Op.addInput(Address);
    Op.addInput(Value);
    block().Ops.push_back(Op);
  }

  void expectRecovery(MedVar Address, bool Recovered) {
    const auto Target = temp(NextId++, 0, 8, A);
    block().Ops.push_back(unary(NdOp::LOAD, Target, Address));
    MedOp Call;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.addInput(Target);
    block().Ops.push_back(Call);
    recoverCallAbi(F, A, {});
    ASSERT_EQ(F.CallInfos.size(), 1U);
    const auto &Info = F.CallInfos[0];
    ASSERT_TRUE(Info.IsIndirect);
    ASSERT_GE(Info.OpIdx, 0);
    ASSERT_LT(static_cast<size_t>(Info.OpIdx), block().Ops.size());
    const auto &RecoveredCall = block().Ops[Info.OpIdx];
    ASSERT_EQ(RecoveredCall.Opcode, NdOp::INDIR_CALL);
    ASSERT_GE(RecoveredCall.NumInputs, 1);
    EXPECT_EQ(RecoveredCall.Inputs[0].Kind, Target.Kind);
    EXPECT_EQ(RecoveredCall.Inputs[0].Id, Target.Id);
    EXPECT_EQ(RecoveredCall.Inputs[0].SSAVer, Target.SSAVer);
    EXPECT_EQ(RecoveredCall.Inputs[0].Size, Target.Size);
    const auto &Args = Info.Args;
    ASSERT_EQ(Args.size(), Recovered ? 0U : 1U);
    if (!Recovered) {
      EXPECT_EQ(Args[0].Kind, Argument.Kind);
      EXPECT_EQ(Args[0].Id, Argument.Id);
      EXPECT_EQ(Args[0].SSAVer, Argument.SSAVer);
      EXPECT_EQ(Args[0].RegOff, Argument.RegOff);
      EXPECT_EQ(Args[0].Size, Argument.Size);
      EXPECT_EQ(Args[0].TheArch, Argument.TheArch);
      EXPECT_EQ(Args[0].RenameTag, Argument.RenameTag);
    }
  }
};

TEST(MedABIPass, SameWidthSpillAddressesPreserveArgumentRecovery) {
  for (uint16_t Width : {1, 2, 4, 8}) {
    SCOPED_TRACE(Width);
    SpillAddressCase C(Width);
    const auto StoredAddress = C.offset(C.Base, 8, Width);
    C.store(StoredAddress, C.Argument);
    C.store(C.offset(C.Base, 16, Width), MedVar::makeConst(42, 1));
    const auto Added = C.offset(C.Base, 24, Width);
    const auto Subtracted = C.offset(Added, 16, Width, NdOp::INT_SUB);
    C.expectRecovery(C.convert(NdOp::COPY, Subtracted, Width), true);
  }
}

TEST(MedABIPass, WidthChangingSpillAddressesStayOpaque) {
  for (auto Opcode : {NdOp::INT_ZEXT, NdOp::INT_SEXT, NdOp::SUBBYTES})
    for (bool ReuseOutput : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Opcode));
      SCOPED_TRACE(ReuseOutput);
      const uint16_t InputSize = Opcode == NdOp::SUBBYTES ? 8 : 4;
      const uint16_t OutputSize = Opcode == NdOp::SUBBYTES ? 4 : 8;
      SpillAddressCase C(InputSize);
      const auto Converted = C.convert(Opcode, C.Base, OutputSize);
      C.store(Converted, C.Argument);
      // Separate conversion results remain opaque even when their source
      // happens to be the same. Exact reuse must retain useful precision.
      C.expectRecovery(ReuseOutput ? Converted
                                   : C.convert(Opcode, C.Base, OutputSize),
                       ReuseOutput);
    }
}

TEST(MedABIPass, ModularSpillOffsetsUseConstantOperandWidth) {
  for (uint16_t Width : {1, 2, 4, 8})
    for (bool SameAddress : {false, true}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(SameAddress);
      SpillAddressCase C(Width);
      // The one-byte constant denotes 1, not its untruncated backing bits.
      const auto Added = C.offset(C.Base, 0x101, 1);
      const auto Restored = C.offset(Added, 1, Width, NdOp::INT_SUB);
      C.store(Restored, C.Argument);
      C.expectRecovery(SameAddress ? C.Base : C.offset(C.Base, 8, Width),
                       SameAddress);
    }
  SpillAddressCase C(8);
  const auto High = C.offset(C.Base, 0x7fffffffffffffffULL, 8);
  const auto Next = C.offset(High, 1, 8);
  C.store(Next, C.Argument);
  C.expectRecovery(C.offset(C.Base, 0x8000000000000000ULL, 8), true);
}

TEST(MedABIPass, SpillRangesRespectModularBoundaries) {
  for (bool Absolute : {false, true})
    for (unsigned Mode = 0; Mode < 3; ++Mode) {
      SCOPED_TRACE(Absolute);
      SCOPED_TRACE(Mode);
      SpillAddressCase C(1);
      auto At = [&](uint64_t Offset) {
        return Absolute ? MedVar::makeConst(Offset, 1)
                        : C.offset(C.Base, Offset, 1);
      };
      // The original eight-byte spill starts at 252. Coordinates model
      // possible aliasing, not hardware behavior at an address-space edge.
      const auto Slot = At(252);
      C.store(Slot, C.Argument);
      // 4 is adjacent, 0 overlaps across the modular boundary, and 256 bytes
      // cover the complete one-byte address domain.
      C.store(At(Mode == 0 ? 4 : 0), MedVar::makeConst(0, Mode == 2 ? 256 : 1));
      C.expectRecovery(Slot, Mode == 0);
    }
}

TEST(MedABIPass, SpillAddressIdentityMustBeUnambiguous) {
  // Defensive malformed-IR cases: an address use disagrees with its defining
  // value. These do not claim coverage of ordinary well-formed lowering.
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    SpillAddressCase C(8);
    const auto Address = C.convert(NdOp::COPY, C.Base, 8);
    C.store(Address, C.Argument);
    auto Other = Address;
    if (Mode == 0)
      Other.RenameTag = 1;
    else if (Mode == 1)
      Other.Size = 4;
    else
      Other.TheArch = Arch::X64;
    // Do not turn partial identifier agreement into an address proof.
    C.expectRecovery(Other, false);
  }
}

TEST(MedABIPass, ExactSpillRecoveryStillRequiresEqualAccessSize) {
  for (uint16_t Size : {4, 8, 16}) {
    SCOPED_TRACE(Size);
    SpillAddressCase C(8);
    auto Value = C.Argument;
    Value.Size = Size;
    C.store(C.Base, Value);
    C.expectRecovery(C.Base, Size == 8);
  }
}

TEST(MedABIPass,
     AArch64IndirectCallRecoversFloatOverflowFromScratchVectorRegs) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  ASSERT_EQ(TRI.FPParamRegs.size(), 8u);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "aarch64_indirect_float_overflow";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const MedVar EntrySP = reg(10, 0, TRI.PointerSize, TRI.StackPointer, TheArch);
  addLiveIn(Block, EntrySP);

  std::vector<MedVar> RegisterArgs;
  for (size_t I = 0; I < TRI.FPParamRegs.size(); ++I) {
    MedVar Arg =
        reg(20 + static_cast<int>(I), 1, 4, TRI.FPParamRegs[I], TheArch);
    Block.Ops.push_back(unary(NdOp::COPY, Arg, MedVar::makeConst(I + 1, 4)));
    RegisterArgs.push_back(Arg);
  }

  std::vector<MedVar> OverflowArgs;
  for (int I = 0; I < 4; ++I) {
    const uint64_t ScratchReg =
        TRI.VecRegBase + static_cast<uint64_t>(16 + I) * TRI.VecRegStride;
    EXPECT_TRUE(TRI.isVectorReg(ScratchReg));
    EXPECT_FALSE(TRI.isFPArgReg(ScratchReg));
    MedVar Arg = reg(40 + I, 1, 4, ScratchReg, TheArch);
    Block.Ops.push_back(unary(NdOp::COPY, Arg, MedVar::makeConst(9 + I, 4)));

    MedVar Address = EntrySP;
    if (I != 0) {
      Address = temp(60 + I, 0, TRI.PointerSize, TheArch);
      Block.Ops.push_back(binary(
          NdOp::INT_ADD, Address, EntrySP,
          MedVar::makeConst(static_cast<uint64_t>(I * 4), TRI.PointerSize)));
    }
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(Address);
    Store.addInput(Arg);
    Block.Ops.push_back(Store);
    OverflowArgs.push_back(Arg);
  }

  MedVar Target = temp(80, 0, TRI.PointerSize, TheArch);
  Block.Ops.push_back(
      unary(NdOp::COPY, Target, MedVar::makeConst(0x2000, TRI.PointerSize)));
  MedOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.Output = reg(90, 1, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Call.addInput(Target);
  Block.Ops.push_back(Call);

  recoverCallAbi(Func, TheArch, {});

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  const std::vector<MedVar> &Args = Func.CallInfos[0].Args;
  ASSERT_EQ(Args.size(), RegisterArgs.size() + OverflowArgs.size());
  for (size_t I = 0; I < RegisterArgs.size(); ++I)
    EXPECT_EQ(Args[I], RegisterArgs[I]);
  for (size_t I = 0; I < OverflowArgs.size(); ++I)
    EXPECT_EQ(Args[RegisterArgs.size() + I], OverflowArgs[I]);
}

TEST(MedTypePass, StackTopResultsAreNotRegisterRestores) {
  for (Arch Architecture : {Arch::X86, Arch::X64})
    for (bool SeparateBlock : {false, true})
      for (unsigned Case = 0; Case != 16; ++Case) {
        SCOPED_TRACE(testing::Message() << unsigned(Architecture) << ':'
                                        << SeparateBlock << ':' << Case);
        const auto &TRI = getTargetRegInfo(Architecture);
        const auto Bytes = TRI.PointerSize;
        MedFunc Func;
        Func.Entry = 0x1000;
        Func.Blocks.resize(SeparateBlock ? 2 : 1);
        auto &Entry = Func.Blocks.front();
        auto &Exit = Func.Blocks.back();
        Entry.Id = 0;
        Entry.StartAddr = Func.Entry;
        if (SeparateBlock) {
          Exit.Id = 1;
          Entry.Succs = {1};
          Exit.Preds = {0};
        }
        const auto SP = reg(1, 0, Bytes, TRI.StackPointer, Architecture);
        const auto Incoming = reg(2, 0, Bytes, TRI.IntReturnReg, Architecture);
        addLiveIn(Entry, SP);
        addLiveIn(Entry, Incoming);
        const auto Slot = reg(1, 1, Bytes, TRI.StackPointer, Architecture);
        Entry.Ops.push_back(
            binary(NdOp::INT_SUB, Slot, SP, MedVar::makeConst(Bytes, Bytes)));
        auto Store = [&](MedVar Address, MedVar Value) {
          MedOp Op;
          Op.Opcode = NdOp::STORE;
          Op.addInput(Address);
          Op.addInput(Value);
          Entry.Ops.push_back(Op);
        };
        Store(Slot, Incoming);
        const auto FP = reg(3, 1, 8, TRI.FPReturnReg, Architecture);
        Entry.Ops.push_back(
            unary(NdOp::FLOAT_INT2FLOAT, FP, MedVar::makeConst(42, 4)));
        // An unchanged entry save may be ignored. A complete computed store,
        // a partial overwrite, or a reload from another incoming register
        // supplies a new integer result; a disjoint store leaves the save.
        if (Case == 1)
          Store(Slot, MedVar::makeConst(17, Bytes));
        else if (Case == 2)
          Store(Slot, MedVar::makeConst(17, 1));
        else if (Case == 3) {
          const auto Other = temp(4, 0, Bytes, Architecture);
          Entry.Ops.push_back(binary(NdOp::INT_SUB, Other, Slot,
                                     MedVar::makeConst(Bytes, Bytes)));
          Store(Other, MedVar::makeConst(17, Bytes));
        } else if (Case == 4)
          Store(Slot, reg(5, 0, Bytes, TRI.StackPointer, Architecture));
        else if (Case == 5) {
          Store(Slot, MedVar::makeConst(17, Bytes));
          Store(Slot, Incoming);
        } else if (Case == 6) {
          const auto Saved = temp(6, 0, Bytes, Architecture);
          Entry.Ops.push_back(unary(NdOp::COPY, Saved, Incoming));
          Store(Slot, Saved);
        }
        if (Case >= 8 && Case != 15)
          Store(Slot, MedVar::makeConst(17, Bytes));
        if (Case == 7 || Case == 8 || Case == 9) {
          const auto Byte = temp(7, 0, 1, Architecture);
          Entry.Ops.push_back(binary(NdOp::SUBBYTES, Byte, Incoming,
                                     MedVar::makeConst(0, Bytes)));
          Store(Slot, Byte);
        }
        if (Case == 9)
          Store(Slot, Incoming);
        if (Case == 10 || Case == 11)
          for (unsigned I = 0; I < Bytes - (Case == 11); ++I) {
            const auto Byte = temp(10 + I, 0, 1, Architecture);
            const auto Address = temp(20 + I, 0, Bytes, Architecture);
            Entry.Ops.push_back(binary(NdOp::SUBBYTES, Byte, Incoming,
                                       MedVar::makeConst(I, Bytes)));
            Entry.Ops.push_back(binary(NdOp::INT_ADD, Address, Slot,
                                       MedVar::makeConst(I, Bytes)));
            Store(Address, Byte);
          }
        if (Case >= 12) {
          const bool StoreHalf = Case != 13;
          MedOp Half;
          Half.Opcode = NdOp::INTRINSIC;
          Half.Output = temp(40, 0, StoreHalf ? 4 : 20, Architecture);
          Half.addInput(MedVar::makeConst(
              unsigned(StoreHalf ? Intrinsic::X86F16CStoreState
                                 : Intrinsic::X86F16CReadState),
              2));
          auto Address = Slot;
          if (Case == 15) {
            Address = temp(41, 0, Bytes, Architecture);
            Entry.Ops.push_back(binary(NdOp::INT_SUB, Address, Slot,
                                       MedVar::makeConst(8, Bytes)));
          }
          if (Architecture == Arch::X86) {
            const auto EffectiveAddress = temp(42, 0, 8, Architecture);
            Entry.Ops.push_back(
                unary(NdOp::INT_ZEXT, EffectiveAddress, Address));
            Address = EffectiveAddress;
          }
          Half.addInput(Address);
          if (StoreHalf)
            Half.addInput(MedVar::makeConst(0, 16));
          Half.addInput(MedVar::makeConst(StoreHalf, 1));
          Half.addInput(MedVar::makeConst(0, 1));
          Half.addInput(MedVar::makeConst(0x1f80, 4));
          ASSERT_TRUE(x86FPStateShapeIsValid(
              static_cast<Intrinsic>(Half.Inputs[0].ConstVal),
              x86FPStateMedShape(Half)));
          Entry.Ops.push_back(Half);
          if (Case == 14)
            Store(Slot, Incoming);
        }
        const auto Result = reg(2, 1, Bytes, TRI.IntReturnReg, Architecture);
        Exit.Ops.push_back(unary(NdOp::LOAD, Result, Slot));
        Exit.Ops.push_back(binary(
            NdOp::INT_ADD, reg(1, 2, Bytes, TRI.StackPointer, Architecture),
            Slot, MedVar::makeConst(Bytes, Bytes)));
        MedOp Return;
        Return.Opcode = NdOp::RETURN;
        Return.addInput(Result);
        Exit.Ops.push_back(Return);

        inferMedTypes(Func, Architecture);

        ASSERT_TRUE(Func.ReturnType);
        const bool Restores = Case == 0 || Case == 3 || Case == 5 ||
                              Case == 6 || Case == 7 || Case == 9 ||
                              Case == 10 || Case == 14 || Case == 15;
        EXPECT_EQ(Func.ReturnType->Kind,
                  Restores ? NdTypeKind::Float : NdTypeKind::Int);
        EXPECT_EQ(Func.ReturnType->Size, Restores ? 8u : Bytes);
      }
}

TEST(MedTypePass, PartialStackRestoresKeepIndependentBytesAcrossPaths) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Reverse : {false, true})
      for (unsigned Case = 0; Case != 6; ++Case) {
        SCOPED_TRACE(testing::Message()
                     << unsigned(A) << ':' << Reverse << ':' << Case);
        const auto &TRI = getTargetRegInfo(A);
        const auto Bytes = TRI.PointerSize;
        MedFunc F;
        F.Entry = 0x1000;
        F.Blocks.resize(4);
        for (int I = 0; I != 4; ++I) {
          F.Blocks[I].Id = I;
          F.Blocks[I].StartAddr = F.Entry + I * 16;
          F.Blocks[I].EndAddr = F.Entry + (I + 1) * 16;
        }
        F.Blocks[0].Succs = {1, 2};
        F.Blocks[1].Preds = F.Blocks[2].Preds = {0};
        F.Blocks[1].Succs = F.Blocks[2].Succs = {3};
        F.Blocks[3].Preds =
            Reverse ? std::vector<int>{2, 1} : std::vector<int>{1, 2};
        if (Case == 5) {
          F.Blocks[1].Preds.push_back(1);
          F.Blocks[1].Succs.push_back(1);
        }
        auto &Entry = F.Blocks[0];
        auto &Exit = F.Blocks[3];
        const auto SP = reg(1, 0, Bytes, TRI.StackPointer, A);
        const auto Incoming = reg(2, 0, Bytes, TRI.IntReturnReg, A);
        addLiveIn(Entry, SP);
        addLiveIn(Entry, Incoming);
        const auto Slot = reg(1, 1, Bytes, TRI.StackPointer, A);
        Entry.Ops.push_back(
            binary(NdOp::INT_SUB, Slot, SP, MedVar::makeConst(Bytes, Bytes)));
        Entry.Ops.push_back(binary(
            NdOp::STORE, {}, Slot,
            Case == 1 || Case == 2 ? MedVar::makeConst(17, Bytes) : Incoming));
        int NextId = 10;
        auto ByteStore = [&](int Block, unsigned Byte, bool Restore) {
          const auto Address = temp(NextId++, 0, Bytes, A);
          auto &Ops = F.Blocks[Block].Ops;
          Ops.push_back(binary(NdOp::INT_ADD, Address, Slot,
                               MedVar::makeConst(Byte, Bytes)));
          auto Value = MedVar::makeConst(99, 1);
          if (Restore) {
            Value = temp(NextId++, 0, 1, A);
            Ops.push_back(binary(NdOp::SUBBYTES, Value, Incoming,
                                 MedVar::makeConst(Byte, Bytes)));
          }
          Ops.push_back(binary(NdOp::STORE, {}, Address, Value));
        };
        if (Case == 1 || Case == 2) {
          for (unsigned I = 0; I != Bytes; ++I) {
            if (Case == 1 || I < Bytes / 2)
              ByteStore(1, I, true);
            if (Case == 1 || I >= Bytes / 2)
              ByteStore(2, I, true);
          }
        } else {
          ByteStore(1, 1, false);
          if (Case == 3)
            ByteStore(1, 1, true);
          if (Case == 4)
            ByteStore(3, 1, true);
        }
        // Rewriting byte zero cannot hide a computed byte on either arm.
        ByteStore(3, 0, true);
        Exit.Ops.push_back(unary(NdOp::FLOAT_INT2FLOAT,
                                 reg(3, 1, 8, TRI.FPReturnReg, A),
                                 MedVar::makeConst(42, 4)));
        const auto Result = reg(2, 1, Bytes, TRI.IntReturnReg, A);
        Exit.Ops.push_back(unary(NdOp::LOAD, Result, Slot));
        Exit.Ops.push_back(binary(NdOp::INT_ADD,
                                  reg(1, 2, Bytes, TRI.StackPointer, A), Slot,
                                  MedVar::makeConst(Bytes, Bytes)));
        Exit.Ops.push_back(unary(NdOp::RETURN, {}, Result));
        inferMedTypes(F, A);
        ASSERT_TRUE(F.ReturnType);
        const bool Restores = Case == 1 || Case == 3 || Case == 4;
        EXPECT_EQ(F.ReturnType->Kind,
                  Restores ? NdTypeKind::Float : NdTypeKind::Int);
        EXPECT_EQ(F.ReturnType->Size, Restores ? 8u : Bytes);
      }
}

TEST(MedTypePass, X86InfersFloatReturnFromX87CarrierExtension) {
  constexpr Arch TheArch = Arch::X86;

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "x87_float_return";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  const MedVar EntrySP = reg(30, 0, TRI.PointerSize, TRI.StackPointer, TheArch);
  addLiveIn(Block, EntrySP);
  const MedVar SavedSlot = temp(31, 0, TRI.PointerSize, TheArch);
  Block.Ops.push_back(
      binary(NdOp::INT_SUB, SavedSlot, EntrySP,
             MedVar::makeConst(TRI.PointerSize, TRI.PointerSize)));
  const MedVar SavedEAX = temp(32, 0, TRI.PointerSize, TheArch);
  MedOp LoadSaved;
  LoadSaved.Opcode = NdOp::LOAD;
  LoadSaved.Output = SavedEAX;
  LoadSaved.addInput(SavedSlot);
  Block.Ops.push_back(LoadSaved);

  const MedVar Scalar = temp(10, 0, 4, TheArch);
  Block.Ops.push_back(binary(NdOp::FLOAT_INT2FLOAT, Scalar,
                             MedVar::makeConst(42, 4),
                             MedVar::makeConst(4, 4)));
  const MedVar Carrier = temp(11, 0, x86reg::FPURegSize, TheArch);
  Block.Ops.push_back(unary(NdOp::FLOAT_FLOAT2FLOAT, Carrier, Scalar));
  // x87 TOP rotation can leave the logical return value in any physical slot.
  const MedVar X87Top = reg(20, 0, x86reg::FPURegSize, x86reg::ST7, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, X87Top, Carrier));
  const MedVar NextSP = temp(33, 0, TRI.PointerSize, TheArch);
  Block.Ops.push_back(
      binary(NdOp::INT_ADD, NextSP, SavedSlot,
             MedVar::makeConst(TRI.PointerSize, TRI.PointerSize)));
  Block.Ops.push_back(
      unary(NdOp::COPY, reg(30, 1, TRI.PointerSize, TRI.StackPointer, TheArch),
            NextSP));
  Block.Ops.push_back(
      unary(NdOp::COPY, reg(40, 1, TRI.PointerSize, TRI.IntReturnReg, TheArch),
            SavedEAX));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(X87Top);
  Block.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Float);
  EXPECT_EQ(Func.ReturnType->Size, 4u);
  EXPECT_TRUE(Func.FPReturnViaX87);
}

TEST(MedTypePass, X86HighReturnsTheFinalX87LoadInsteadOfEntryEAX) {
  constexpr Arch A = Arch::X86;
  const auto &TRI = getTargetRegInfo(A);
  for (uint16_t Bytes : {sizeof(float), sizeof(double)}) {
    SCOPED_TRACE(Bytes);
    MedFunc Func;
    Func.Name = "floating_return";
    Func.Entry = 0x1000;
    MedBlock &Block = Func.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    const MedVar EntrySP = reg(1, 0, TRI.PointerSize, TRI.StackPointer, A);
    addLiveIn(Block, EntrySP);
    const MedVar Scalar = temp(2, 1, Bytes, A);
    Block.Ops.push_back(binary(NdOp::FLOAT_INT2FLOAT, Scalar,
                               MedVar::makeConst(42, 4),
                               MedVar::makeConst(Bytes, 4)));
    const MedVar Wide = temp(3, 1, x86reg::FPURegSize, A);
    const MedVar Slot = reg(4, 1, Wide.Size, x86reg::ST7, A);
    Block.Ops.push_back(unary(NdOp::FLOAT_FLOAT2FLOAT, Wide, Scalar));
    Block.Ops.push_back(unary(NdOp::COPY, Slot, Wide));
    Block.Ops.push_back(
        binary(NdOp::INT_ADD, reg(1, 1, TRI.PointerSize, TRI.StackPointer, A),
               EntrySP, MedVar::makeConst(Bytes, TRI.PointerSize)));
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.addInput(reg(5, 0, TRI.PointerSize, TRI.IntReturnReg, A));
    Block.Ops.push_back(Return);

    inferMedTypes(Func, A);
    ASSERT_TRUE(Func.FPReturnViaX87);
    ASSERT_FALSE(Func.ExplicitX87ReturnValue);
    MedToHighConverter Converter;
    const HighFunc High = Converter.convert(Func, A);
    ASSERT_FALSE(High.Body.empty());
    const auto &Last = High.Body.back();
    ASSERT_EQ(Last.Kind, StmtKind::Return);
    ASSERT_TRUE(Last.RetVal);
    ASSERT_TRUE(Last.RetVal->Type);
    EXPECT_EQ(Last.RetVal->Type->Kind, NdTypeKind::Float);
    EXPECT_EQ(Last.RetVal->Type->Size, Bytes);

    auto Result = [&]() {
      return implicitX87LoadResult(Func, Block, Block.Ops.back(), A);
    };
    ASSERT_NE(Result(), nullptr);
    EXPECT_EQ(*Result(), Slot);
    Block.Ops.erase(Block.Ops.end() - 2);
    ASSERT_NE(Result(), nullptr);
    Func.ExplicitX87ReturnValue = true;
    EXPECT_EQ(Result(), nullptr);
    Func.ExplicitX87ReturnValue = false;
    Func.ConsumesX87Argument = true;
    EXPECT_EQ(Result(), nullptr);
    Func.ConsumesX87Argument = false;
    auto &Copy = Block.Ops[Block.Ops.size() - 2];
    Copy.Inputs[0].SSAVer++;
    EXPECT_EQ(Result(), nullptr);
    Copy.Inputs[0] = Wide;
    Copy.Output.Size = Bytes;
    EXPECT_EQ(Result(), nullptr);
    Copy.Output = Slot;
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.addInput(MedVar::makeConst(0x2000, TRI.PointerSize));
    Block.Ops.insert(Block.Ops.end() - 1, Call);
    EXPECT_EQ(Result(), nullptr);
    Block.Ops[Block.Ops.size() - 2] = unary(NdOp::COPY, Slot, Slot);
    EXPECT_EQ(Result(), nullptr);
  }
}

TEST(MedDCE, X86KeepsTheX87ReturnForReturnTyping) {
  // `push eax; call 1f; 1: pop eax; ...; fld dword [esp]; pop eax; ret`: an
  // i386 PIC function returning `float`.  LowIR's RETURN reads only EAX.  The
  // result is left in logical st0 (physical ST7 after the `fld`), which only
  // return typing and the RETURN emitter read.  The final `pop eax` loads
  // through the address the PIC thunk left, so typing proves it a register
  // restore only by the stack advance after it.  Register DCE must keep both.
  // An x87 write that a later write of the same slot replaces is still dead.
  constexpr Arch TheArch = Arch::X86;

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "x87_float_return_after_dce";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  const MedVar PointerSize =
      MedVar::makeConst(TRI.PointerSize, TRI.PointerSize);
  auto store = [&](const MedVar &Address, const MedVar &Value) {
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(Address);
    Store.addInput(Value);
    Block.Ops.push_back(Store);
  };
  auto load = [&](const MedVar &Output, const MedVar &Address) {
    Block.Ops.push_back(unary(NdOp::LOAD, Output, Address));
  };

  const MedVar EntrySP = reg(30, 0, TRI.PointerSize, TRI.StackPointer, TheArch);
  const MedVar EntryEAX =
      reg(40, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  addLiveIn(Block, EntrySP);
  addLiveIn(Block, EntryEAX);

  const MedVar PushedSP =
      reg(30, 1, TRI.PointerSize, TRI.StackPointer, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_SUB, PushedSP, EntrySP, PointerSize));
  store(PushedSP, EntryEAX);
  const MedVar ThunkSP = reg(30, 2, TRI.PointerSize, TRI.StackPointer, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_SUB, ThunkSP, PushedSP, PointerSize));
  store(ThunkSP, MedVar::makeConst(0x100C, TRI.PointerSize));
  const MedVar PicBase = temp(31, 0, TRI.PointerSize, TheArch);
  load(PicBase, ThunkSP);
  const MedVar AfterThunk = temp(34, 0, TRI.PointerSize, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_ADD, AfterThunk, ThunkSP, PointerSize));

  const MedVar Replaced = temp(12, 0, x86reg::FPURegSize, TheArch);
  Block.Ops.push_back(binary(NdOp::FLOAT_INT2FLOAT, Replaced,
                             MedVar::makeConst(7, 4),
                             MedVar::makeConst(x86reg::FPURegSize, 4)));
  const MedVar StaleTop = reg(20, 1, x86reg::FPURegSize, x86reg::ST7, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, StaleTop, Replaced));

  const MedVar Scalar = temp(10, 0, 4, TheArch);
  Block.Ops.push_back(binary(NdOp::FLOAT_INT2FLOAT, Scalar,
                             MedVar::makeConst(42, 4),
                             MedVar::makeConst(4, 4)));
  const MedVar Carrier = temp(11, 0, x86reg::FPURegSize, TheArch);
  Block.Ops.push_back(unary(NdOp::FLOAT_FLOAT2FLOAT, Carrier, Scalar));
  const MedVar X87Top = reg(20, 2, x86reg::FPURegSize, x86reg::ST7, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, X87Top, Carrier));

  const MedVar Restored = temp(32, 0, TRI.PointerSize, TheArch);
  load(Restored, AfterThunk);
  const MedVar RestoredEAX =
      reg(40, 1, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, RestoredEAX, Restored));
  const MedVar Advanced = temp(33, 0, TRI.PointerSize, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_ADD, Advanced, AfterThunk, PointerSize));
  const MedVar PoppedSP =
      reg(30, 3, TRI.PointerSize, TRI.StackPointer, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, PoppedSP, Advanced));

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(RestoredEAX);
  Block.Ops.push_back(Return);

  LowToMedConverter().runRegisterDce(Func, TheArch);

  auto defines = [&](const MedVar &V) {
    return std::any_of(
        Block.Ops.begin(), Block.Ops.end(), [&](const MedOp &Op) {
          return Op.Output.Id == V.Id && Op.Output.SSAVer == V.SSAVer;
        });
  };
  EXPECT_TRUE(defines(X87Top));
  EXPECT_TRUE(defines(Carrier));
  EXPECT_TRUE(defines(PoppedSP));
  EXPECT_FALSE(defines(StaleTop));
  EXPECT_FALSE(defines(Replaced));

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Float);
  EXPECT_EQ(Func.ReturnType->Size, 4u);
  EXPECT_TRUE(Func.FPReturnViaX87);
}

// A shared epilogue merges both return registers. Each path writing the
// integer after the double it leaves in XMM0 returns the integer (find's
// get_relative_timestamp); a loop counter that a branch decides on, beside a
// floating accumulator, is no result.
TEST(MedTypePass, MergedEpiloguesReturnTheRegisterWrittenLast) {
  constexpr Arch TheArch = Arch::X64;
  const auto &TRI = getTargetRegInfo(TheArch);
  for (const auto &[Counter, Stack] :
       {std::pair{false, false}, {true, false}, {false, true}, {true, true}}) {
    SCOPED_TRACE(testing::Message() << Stack << ":" << Counter);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      Func.Blocks[I].Id = I;
      Func.Blocks[I].StartAddr = 0x1000 + 0x10 * I;
    }
    Func.Blocks[0].Succs = {1, 2};
    Func.Blocks[1].Preds = Func.Blocks[2].Preds = {0};
    Func.Blocks[1].Succs = Func.Blocks[2].Succs = {3};
    Func.Blocks[3].Preds = {1, 2};
    const MedVar SP = reg(4, 0, 8, TRI.StackPointer, TheArch);
    addLiveIn(Func.Blocks[0], SP);
    const MedVar Slot = reg(4, 1, 8, TRI.StackPointer, TheArch);
    Func.Blocks[0].Ops.push_back(
        binary(NdOp::INT_SUB, Slot, SP, MedVar::makeConst(8, 8)));
    auto IntegerResult = [&](std::vector<MedOp> &Ops, MedVar Result,
                             MedVar Value) {
      if (Stack) {
        MedOp Store;
        Store.Opcode = NdOp::STORE;
        Store.addInput(Slot);
        Store.addInput(Value);
        Ops.push_back(Store);
        Ops.push_back(unary(NdOp::LOAD, Result, Slot));
      } else
        Ops.push_back(unary(NdOp::COPY, Result, Value));
    };
    const MedVar Limit = reg(1, 0, 8, x86reg::RDI, TheArch);
    addLiveIn(Func.Blocks[0], Limit);
    const MedVar Zero = temp(2, 1, 1, TheArch);
    Func.Blocks[0].Ops.push_back(
        binary(NdOp::INT_EQUAL, Zero, Limit, MedVar::makeConst(0, 8)));
    MedOp Branch;
    Branch.Opcode = NdOp::COND_BR;
    Branch.addInput(MedVar::makeConst(0x1020, 8));
    Branch.addInput(Zero);
    Func.Blocks[0].Ops.push_back(Branch);

    const MedVar Sum = reg(10, 1, 8, TRI.FPReturnReg, TheArch);
    const MedVar Count = reg(20, 1, 8, TRI.IntReturnReg, TheArch);
    auto &Body = Func.Blocks[1].Ops;
    Body.push_back(binary(NdOp::FLOAT_INT2FLOAT, Sum, MedVar::makeConst(42, 8),
                          MedVar::makeConst(8, 4)));
    if (Counter) {
      Body.push_back(
          binary(NdOp::INT_ADD, Count, Limit, MedVar::makeConst(1, 8)));
      const MedVar More = temp(3, 1, 1, TheArch);
      Body.push_back(binary(NdOp::INT_LESS, More, Count, Limit));
      MedOp Loop;
      Loop.Opcode = NdOp::COND_BR;
      Loop.addInput(MedVar::makeConst(0x1030, 8));
      Loop.addInput(More);
      Body.push_back(Loop);
    } else {
      IntegerResult(Body, Count, MedVar::makeConst(1, 8));
    }
    const MedVar Square = reg(10, 2, 8, TRI.FPReturnReg, TheArch);
    const MedVar None = reg(20, 2, 8, TRI.IntReturnReg, TheArch);
    auto &Other = Func.Blocks[2].Ops;
    Other.push_back(binary(NdOp::FLOAT_INT2FLOAT, Square,
                           MedVar::makeConst(7, 8), MedVar::makeConst(8, 4)));
    IntegerResult(Other, None, MedVar::makeConst(0, 8));

    auto &Epilogue = Func.Blocks[3];
    PhiNode Float;
    Float.Output = reg(10, 3, 8, TRI.FPReturnReg, TheArch);
    Float.Args = {{1, Sum}, {2, Square}};
    PhiNode Integer;
    Integer.Output = reg(20, 3, 8, TRI.IntReturnReg, TheArch);
    Integer.Args = {{1, Count}, {2, None}};
    Epilogue.Phis = {Float, Integer};
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.addInput(Integer.Output);
    Epilogue.Ops.push_back(Return);

    inferMedTypes(Func, TheArch);
    ASSERT_TRUE(Func.ReturnType);
    EXPECT_EQ(Func.ReturnType->Kind,
              Counter ? NdTypeKind::Float : NdTypeKind::Int);
  }
}

TEST(MedTypePass, AResultAMaskSelectsIsAsWideAsItsNumbers) {
  // `cmpltsd; andpd; andnpd; orpd` returns one of two numbers by a mask of
  // their lane.  What the mask selects from tells the result, not the bitwise
  // operations that put it together: the same over integers is no number.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  for (const uint16_t Bytes : {sizeof(float), sizeof(double)})
    for (const bool Numbers : {true, false}) {
      SCOPED_TRACE(testing::Message() << Bytes << " bytes, " << Numbers);
      MedFunc Func;
      Func.Entry = 0x1000;
      Func.Name = "masked_result";
      Func.Blocks.resize(1);
      auto &Ops = Func.Blocks.front().Ops;
      const auto Lane = [&](int Id, uint64_t Value) {
        const MedVar Low = temp(Id, 1, Bytes, TheArch);
        Ops.push_back(binary(Numbers ? NdOp::FLOAT_INT2FLOAT : NdOp::INT_ADD,
                             Low, MedVar::makeConst(Value, Bytes),
                             Numbers ? MedVar::makeConst(Bytes, 4)
                                     : MedVar::makeConst(1, Bytes)));
        const MedVar Wide = temp(Id + 1, 1, 16, TheArch);
        Ops.push_back(
            binary(NdOp::CONCAT, Wide, MedVar::makeConst(0, 16 - Bytes), Low));
        return Wide;
      };
      const MedVar Less = Lane(10, 42), Greater = Lane(20, 7);
      const MedVar Mask = temp(30, 1, 16, TheArch);
      Ops.push_back(unary(NdOp::LOAD, Mask, MedVar::makeConst(0x140002000, 8)));
      const MedVar Rest = temp(31, 1, 16, TheArch);
      const MedVar Left = temp(32, 1, 16, TheArch);
      const MedVar Right = temp(33, 1, 16, TheArch);
      Ops.push_back(unary(NdOp::INT_NOT, Rest, Mask));
      Ops.push_back(binary(NdOp::INT_AND, Left, Less, Mask));
      Ops.push_back(binary(NdOp::INT_AND, Right, Rest, Greater));
      Ops.push_back(binary(
          NdOp::INT_OR, reg(40, 1, 16, TRI.FPReturnReg, TheArch), Left, Right));
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.addInput(reg(41, 0, 8, TRI.IntReturnReg, TheArch));
      Ops.push_back(Return);

      inferMedTypes(Func, TheArch);
      const bool Number =
          Func.ReturnType && Func.ReturnType->Kind == NdTypeKind::Float;
      EXPECT_EQ(Number, Numbers);
      if (Number)
        EXPECT_EQ(Func.ReturnType->Size, Bytes);
    }
}

TEST(MedDCE, X86KeepsTheStackPointerWriteThatCommitsARuntimeAllocation) {
  // `push ebp; mov ebp,esp; mov esi,esp; sub esi,edx; mov esp,esi; ...;
  // mov esp,ebp; pop ebp; ret`: an i386 VLA whose array is addressed through
  // ESI.  Nothing reads the lowered ESP before the epilogue restores it from
  // EBP, but that write reserves the array's memory, and the emitter lowers it
  // to an alloca.  A constant stack adjustment that nothing reads stays dead.
  constexpr Arch TheArch = Arch::X86;

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "vla_without_later_stack_reads";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  const uint16_t Width = TRI.PointerSize;
  auto sp = [&](int SSAVer) {
    return reg(30, SSAVer, Width, TRI.StackPointer, TheArch);
  };
  auto store = [&](const MedVar &Address, const MedVar &Value) {
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(Address);
    Store.addInput(Value);
    Block.Ops.push_back(Store);
  };

  const MedVar EntryEBP = reg(31, 0, Width, x86reg::RBP, TheArch);
  const MedVar EntryEDX = reg(32, 0, Width, x86reg::RDX, TheArch);
  addLiveIn(Block, sp(0));
  addLiveIn(Block, EntryEBP);
  addLiveIn(Block, EntryEDX);

  Block.Ops.push_back(
      binary(NdOp::INT_SUB, sp(1), sp(0), MedVar::makeConst(4, Width)));
  store(sp(1), EntryEBP);
  const MedVar FrameEBP = reg(31, 1, Width, x86reg::RBP, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, FrameEBP, sp(1)));
  const MedVar Size = temp(40, 0, Width, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_AND, Size, EntryEDX,
                             MedVar::makeConst(0xFFFFFFF0, Width)));
  const MedVar ArrayESI = reg(33, 0, Width, x86reg::RSI, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_SUB, ArrayESI, sp(1), Size));
  const MedVar Commit = sp(2);
  Block.Ops.push_back(unary(NdOp::COPY, Commit, ArrayESI));
  store(ArrayESI, MedVar::makeConst(7, Width));
  const MedVar Unread = sp(3);
  Block.Ops.push_back(
      binary(NdOp::INT_SUB, Unread, Commit, MedVar::makeConst(16, Width)));
  Block.Ops.push_back(unary(NdOp::COPY, sp(4), FrameEBP));
  const MedVar RestoredEBP = reg(31, 2, Width, x86reg::RBP, TheArch);
  Block.Ops.push_back(unary(NdOp::LOAD, RestoredEBP, sp(4)));
  Block.Ops.push_back(
      binary(NdOp::INT_ADD, sp(5), sp(4), MedVar::makeConst(4, Width)));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Block.Ops.push_back(Return);

  LowToMedConverter().runRegisterDce(Func, TheArch);

  auto defines = [&](const MedVar &V) {
    return std::any_of(
        Block.Ops.begin(), Block.Ops.end(), [&](const MedOp &Op) {
          return Op.Output.Id == V.Id && Op.Output.SSAVer == V.SSAVer;
        });
  };
  EXPECT_TRUE(defines(Commit));
  EXPECT_TRUE(defines(Size));
  EXPECT_TRUE(defines(sp(5)));
  EXPECT_FALSE(defines(Unread));
}

TEST(MedDCE, X86KeepsArgumentSetupFromTheBlockBeforeTheCallArms) {
  // `lea ecx, [ebx+eax+G@GOTOFF]; test dl, 16; jne 1f; mov edx, eax;
  // call addv; ...; 1: mov edx, eax; call xorv`: clang's internal i386
  // convention passes the pointer in ECX, which both arms share, so it is set
  // up before the branch.  It stays live even though neither call is first in
  // its block.
  constexpr Arch TheArch = Arch::X86;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "argument_setup_before_call_arms";
  Func.Blocks.resize(3);
  for (int I = 0; I < 3; ++I)
    Func.Blocks[I].Id = I;
  Func.Blocks[0].Succs = {1, 2};
  Func.Blocks[1].Preds = {0};
  Func.Blocks[2].Preds = {0};

  const MedVar EntryEAX =
      reg(40, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  addLiveIn(Func.Blocks[0], EntryEAX);
  const MedVar Pointer = reg(41, 1, TRI.PointerSize, x86reg::RCX, TheArch);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, Pointer, MedVar::makeConst(0x5000, TRI.PointerSize)));
  MedOp Branch;
  Branch.Opcode = NdOp::COND_BR;
  Branch.addInput(MedVar::makeConst(0x1010, TRI.PointerSize));
  Branch.addInput(MedVar::makeConst(1, 1));
  Func.Blocks[0].Ops.push_back(Branch);

  for (int Arm = 1; Arm < 3; ++Arm) {
    MedBlock &Block = Func.Blocks[Arm];
    Block.Ops.push_back(
        unary(NdOp::COPY, reg(42, Arm, TRI.PointerSize, x86reg::RDX, TheArch),
              EntryEAX));
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Output = reg(40, Arm, TRI.PointerSize, TRI.IntReturnReg, TheArch);
    Call.addInput(MedVar::makeConst(0x2000 + Arm, TRI.PointerSize));
    Block.Ops.push_back(Call);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Block.Ops.push_back(Return);
  }

  LowToMedConverter().runRegisterDce(Func, TheArch);

  const auto &Ops = Func.Blocks[0].Ops;
  EXPECT_TRUE(std::any_of(Ops.begin(), Ops.end(), [&](const MedOp &Op) {
    return Op.Output.Id == Pointer.Id && Op.Output.SSAVer == Pointer.SSAVer;
  }));
}

namespace {

/// The calling convention's view of a register argument \p LiveIn.
MedVar registerParam(const MedVar &LiveIn) {
  MedVar P = LiveIn;
  P.Kind = MedVar::Param;
  return P;
}

/// `RETURN CONCAT(SUBBYTES(Upper, 1), Low)`: the byte-register merge a
/// `mov al, ...; ret` leaves in front of the return.
MedVar pushByteMerge(MedBlock &Block, const MedVar &Upper, const MedVar &Low,
                     int FirstTemp, Arch TheArch) {
  const MedVar High = temp(FirstTemp, 0, Upper.Size - 1, TheArch);
  Block.Ops.push_back(
      binary(NdOp::SUBBYTES, High, Upper, MedVar::makeConst(1, Upper.Size)));
  const MedVar Merged = temp(FirstTemp + 1, 0, Upper.Size, TheArch);
  Block.Ops.push_back(binary(NdOp::CONCAT, Merged, High, Low));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Merged);
  Block.Ops.push_back(Return);
  return Merged;
}

} // namespace

TEST(MedTypePass, ByteResultOverUndefinedEntryRegisterIsOneByte) {
  // `mov al, 1; ret`: RAX is not a parameter, so only AL is defined.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryRAX = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  addLiveIn(Block, EntryRAX);
  const MedVar AL = reg(2, 1, 1, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, AL, MedVar::makeConst(1, 1)));
  pushByteMerge(Block, EntryRAX, AL, 10, TheArch);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, 1u);
}

TEST(MedTypePass, ByteResultZeroExtendedThroughAnotherRegisterIsOneByte) {
  // `sete al; mov r14d, eax; ...; mov eax, r14d; ret`: the 32-bit copy
  // carries AL over the entry RAX's undefined bytes, and the zero extension
  // back into RAX defines nothing above AL.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryRAX = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  addLiveIn(Block, EntryRAX);
  const MedVar AL = reg(2, 1, 1, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, AL, MedVar::makeConst(1, 1)));
  const MedVar Kept = temp(10, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_AND, Kept, EntryRAX,
                             MedVar::makeConst(~uint64_t{0xff}, 8)));
  const MedVar Byte = temp(11, 0, 8, TheArch);
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, Byte, AL));
  const MedVar Merged = temp(12, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_OR, Merged, Kept, Byte));
  const MedVar R14D = reg(13, 1, 4, x86reg::R14, TheArch);
  Block.Ops.push_back(
      binary(NdOp::SUBBYTES, R14D, Merged, MedVar::makeConst(0, 4)));
  const MedVar Result = reg(1, 2, 8, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, Result, R14D));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Result);
  Block.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, 1u);
}

TEST(MedTypePass, ByteSetOverACallClobberIsOneByte) {
  // `call f; test eax, eax; setne dl; mov eax, edx; ret`: f leaves its
  // scratch in RDX, so of what EAX returns only DL is defined.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.CallSiteId = 1;
  Call.Output = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(0x2000, 8));
  Block.Ops.push_back(Call);
  const MedVar Clobbered = reg(2, 1, 8, x86reg::RDX, TheArch);
  Func.CallClobbers.push_back({Clobbered, 1});
  const MedVar Nonzero = temp(10, 0, 1, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_NOTEQUAL, Nonzero, Call.Output,
                             MedVar::makeConst(0, 8)));
  const MedVar Kept = temp(11, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_AND, Kept, Clobbered,
                             MedVar::makeConst(~uint64_t{0xff}, 8)));
  const MedVar Byte = temp(12, 0, 8, TheArch);
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, Byte, Nonzero));
  const MedVar Merged = temp(13, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_OR, Merged, Kept, Byte));
  const MedVar EDX = reg(2, 2, 4, x86reg::RDX, TheArch);
  Block.Ops.push_back(
      binary(NdOp::SUBBYTES, EDX, Merged, MedVar::makeConst(0, 4)));
  const MedVar Result = reg(1, 2, 8, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, Result, EDX));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Result);
  Block.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, 1u);
}

TEST(MedTypePass, AnIntCallsWordReturnedPastAnAArch64RetIsFourBytes) {
  // `bl f; ldp x29, x30, [sp], #16; ret`: f returns a 32-bit int in W0, the
  // rest of X0 being what the call left, and the `ret` names the link
  // register it returns to, not X0: of what X0 returns only the word is
  // defined, whether the merge is in the return's block or the one before.
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  for (const bool Before : {false, true}) {
    SCOPED_TRACE(Before);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Blocks.resize(Before ? 2 : 1);
    for (size_t I = 0; I < Func.Blocks.size(); ++I)
      Func.Blocks[I].Id = static_cast<int>(I);
    if (Before) {
      Func.Blocks[0].Succs = {1};
      Func.Blocks[1].Preds = {0};
    }
    MedBlock &Call = Func.Blocks[0];
    MedOp Invoke;
    Invoke.Opcode = NdOp::CALL;
    Invoke.CallSiteId = 1;
    const MedVar Word = temp(10, 0, 4, TheArch);
    Invoke.Output = Word;
    Invoke.addInput(MedVar::makeConst(0x2000, 8));
    Call.Ops.push_back(Invoke);
    const MedVar Clobbered = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
    Func.CallClobbers.push_back({Clobbered, 1});
    const MedVar Upper = temp(11, 0, 4, TheArch);
    Call.Ops.push_back(
        binary(NdOp::SUBBYTES, Upper, Clobbered, MedVar::makeConst(4, 4)));
    Call.Ops.push_back(binary(
        NdOp::CONCAT, reg(1, 2, 8, TRI.IntReturnReg, TheArch), Upper, Word));
    MedBlock &Exit = Func.Blocks.back();
    const MedVar Link = temp(12, 0, 8, TheArch);
    Exit.Ops.push_back(
        unary(NdOp::LOAD, Link, reg(20, 0, 8, TRI.StackPointer, TheArch)));
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.addInput(Link);
    Exit.Ops.push_back(Return);

    inferMedTypes(Func, TheArch);

    ASSERT_TRUE(Func.ReturnType);
    EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
    EXPECT_EQ(Func.ReturnType->Size, 4u);
  }
}

TEST(MedTypePass, MaskedByteMergeOverUndefinedEntryRegisterIsOneByte) {
  // `sete al; ret` merges the byte as `(RAX & ~0xFF) | zext(ZF)`.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryRAX = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  addLiveIn(Block, EntryRAX);
  MedVar ZF;
  ZF.Kind = MedVar::Flag;
  ZF.Id = 2;
  ZF.Size = 1;
  ZF.RegOff = x86reg::ZF;
  ZF.TheArch = TheArch;
  Block.Ops.push_back(binary(NdOp::INT_EQUAL, ZF,
                             reg(3, 0, 8, x86reg::RCX, TheArch),
                             MedVar::makeConst(0, 8)));
  const MedVar Kept = temp(10, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_AND, Kept, EntryRAX,
                             MedVar::makeConst(~uint64_t{0xff}, 8)));
  const MedVar Byte = temp(11, 0, 8, TheArch);
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, Byte, ZF));
  const MedVar Merged = temp(12, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_OR, Merged, Kept, Byte));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Merged);
  Block.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, 1u);
}

TEST(MedTypePass, FirstRegisterDefinitionAtVersionZeroIsDefined) {
  // R9 is not live in, so its first definition takes SSA version 0, as an
  // entry value does; `mov al, r9b` still returns a defined byte.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryRAX = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  addLiveIn(Block, EntryRAX);
  const MedVar R9B = reg(2, 0, 1, x86reg::R9, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, R9B, MedVar::makeConst(0, 1)));
  pushByteMerge(Block, EntryRAX, R9B, 10, TheArch);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, 1u);
}

TEST(MedTypePass, ByteResultOverDefinedRegisterKeepsItsWidth) {
  // `mov rax, [rcx]; mov al, 1; ret` defines every byte of RAX.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryRCX = reg(3, 0, 8, x86reg::RCX, TheArch);
  addLiveIn(Block, EntryRCX);
  Func.Params.push_back(registerParam(EntryRCX));
  const MedVar Loaded = temp(4, 0, 8, TheArch);
  MedOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Output = Loaded;
  Load.addInput(EntryRCX);
  Block.Ops.push_back(Load);
  const MedVar RAX = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, RAX, Loaded));
  const MedVar AL = reg(2, 1, 1, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, AL, MedVar::makeConst(1, 1)));
  pushByteMerge(Block, RAX, AL, 10, TheArch);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Size, 8u);
}

TEST(MedTypePass, ByteResultOnOnePathBoundsEveryPath) {
  // `xor eax, eax; ret` on one path and `mov al, 1; ret` on the other: the
  // result is the one byte both paths define.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(3);
  for (int I = 0; I < 3; ++I)
    Func.Blocks[I].Id = I;
  Func.Blocks[0].Succs = {1, 2};
  Func.Blocks[1].Preds = {0};
  Func.Blocks[2].Preds = {0};
  const MedVar EntryRAX = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  addLiveIn(Func.Blocks[0], EntryRAX);
  const MedVar Zero = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Func.Blocks[1].Ops.push_back(
      unary(NdOp::INT_ZEXT, Zero, MedVar::makeConst(0, 4)));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Zero);
  Func.Blocks[1].Ops.push_back(Return);
  const MedVar AL = reg(2, 1, 1, TRI.IntReturnReg, TheArch);
  Func.Blocks[2].Ops.push_back(unary(NdOp::COPY, AL, MedVar::makeConst(1, 1)));
  pushByteMerge(Func.Blocks[2], EntryRAX, AL, 10, TheArch);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Size, 1u);
}

TEST(MedTypePass, BytesJoinedBitwiseAreOneByteWhereEitherIs) {
  // `sete al; setnp cl; and eax, ecx; ret`, as Go's f64equal returns its
  // bool: each byte write keeps what its register held above it, which no
  // argument set, and a bitwise operation computes each byte from the same
  // byte of its operands.  Only AL is defined; read whole, the result was
  // four bytes, three of them the entry RAX's and RCX's.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryRAX = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  const MedVar EntryRCX = reg(3, 0, 8, x86reg::RCX, TheArch);
  addLiveIn(Block, EntryRAX);
  addLiveIn(Block, EntryRCX);
  const MedVar AL = reg(2, 1, 1, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, AL, MedVar::makeConst(1, 1)));
  const MedVar CL = reg(4, 1, 1, x86reg::RCX, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, CL, MedVar::makeConst(0, 1)));
  const auto Merge = [&](const MedVar &Upper, const MedVar &Low, int Id) {
    const MedVar Kept = temp(Id, 0, 8, TheArch);
    Block.Ops.push_back(binary(NdOp::INT_AND, Kept, Upper,
                               MedVar::makeConst(~uint64_t{0xff}, 8)));
    const MedVar Byte = temp(Id + 1, 0, 8, TheArch);
    Block.Ops.push_back(unary(NdOp::INT_ZEXT, Byte, Low));
    const MedVar Merged = temp(Id + 2, 0, 8, TheArch);
    Block.Ops.push_back(binary(NdOp::INT_OR, Merged, Kept, Byte));
    const MedVar Word = temp(Id + 3, 0, 4, TheArch);
    Block.Ops.push_back(
        binary(NdOp::SUBBYTES, Word, Merged, MedVar::makeConst(0, 4)));
    return Word;
  };
  const MedVar EAX = Merge(EntryRAX, AL, 10);
  const MedVar ECX = Merge(EntryRCX, CL, 20);
  const MedVar Joined = temp(30, 0, 4, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_AND, Joined, EAX, ECX));
  const MedVar Result = reg(1, 2, 8, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, Result, Joined));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Result);
  Block.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, 1u);
}

TEST(MedTypePass, AZeroMaskArmMustBelongToTheSameValue) {
  // Only the low byte of the other operand is defined. A word-wide
  // mask can prove the rest are zero, unless the kept bytes survive.
  constexpr Arch A = Arch::X86;
  enum Kept { Literal, Copied, Nonzero, Address, Parameter };
  for (auto K : {Literal, Copied, Nonzero, Address, Parameter}) {
    SCOPED_TRACE(K);
    MedFunc F;
    auto &B = F.Blocks.emplace_back();
    const MedVar Byte = MedVar::makeConst(1, 1);
    const MedVar Partial = temp(10, 0, 4, A);
    B.Ops.push_back(
        binary(NdOp::CONCAT, Partial, MedVar::makeUnspecified(3, A), Byte));
    const MedVar Extended = temp(11, 0, 4, A);
    B.Ops.push_back(unary(NdOp::INT_ZEXT, Extended, Byte));
    MedVar Arm = temp(0, 0, 4, A);
    MedVar Value = MedVar::makeConst(0, 4, ConstantAddressProvenance::Scalar);
    if (K == Nonzero)
      Value.ConstVal = 0x100;
    if (K == Address)
      Value.Provenance = ConstantAddressProvenance::DataAddress;
    if (K == Literal)
      Arm = Value;
    else
      B.Ops.push_back(unary(NdOp::COPY, Arm, Value));
    if (K == Parameter) {
      // Parameter indices and SSA temporary IDs are different namespaces.
      Arm.Kind = MedVar::Param;
      F.Params.push_back(Arm);
    }
    const MedVar Mask = temp(12, 0, 4, A);
    B.Ops.push_back(binary(NdOp::INT_OR, Mask, Extended, Arm));
    const MedVar Result = reg(13, 1, 4, x86reg::RAX, A);
    B.Ops.push_back(binary(NdOp::INT_AND, Result, Partial, Mask));
    const unsigned Width = K == Literal || K == Copied ? 4 : 1;
    EXPECT_EQ(definedIntegerResultBytes(F, A, {Result}, {}), Width);
  }
}

TEST(MedTypePass, BytesJoinedBitwiseOverArgumentsKeepTheirWidth) {
  // The same `sete al; setnp cl; and eax, ecx; ret` where RAX and RCX each
  // carry an argument: every byte the byte writes keep is defined, so the
  // result keeps its four bytes.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryRAX = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  const MedVar EntryRCX = reg(3, 0, 8, x86reg::RCX, TheArch);
  addLiveIn(Block, EntryRAX);
  addLiveIn(Block, EntryRCX);
  Func.Params.push_back(registerParam(EntryRAX));
  Func.Params.push_back(registerParam(EntryRCX));
  const MedVar AL = reg(2, 1, 1, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, AL, MedVar::makeConst(1, 1)));
  const MedVar CL = reg(4, 1, 1, x86reg::RCX, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, CL, MedVar::makeConst(0, 1)));
  const auto Merge = [&](const MedVar &Upper, const MedVar &Low, int Id) {
    const MedVar Kept = temp(Id, 0, 8, TheArch);
    Block.Ops.push_back(binary(NdOp::INT_AND, Kept, Upper,
                               MedVar::makeConst(~uint64_t{0xff}, 8)));
    const MedVar Byte = temp(Id + 1, 0, 8, TheArch);
    Block.Ops.push_back(unary(NdOp::INT_ZEXT, Byte, Low));
    const MedVar Merged = temp(Id + 2, 0, 8, TheArch);
    Block.Ops.push_back(binary(NdOp::INT_OR, Merged, Kept, Byte));
    const MedVar Word = temp(Id + 3, 0, 4, TheArch);
    Block.Ops.push_back(
        binary(NdOp::SUBBYTES, Word, Merged, MedVar::makeConst(0, 4)));
    return Word;
  };
  const MedVar EAX = Merge(EntryRAX, AL, 10);
  const MedVar ECX = Merge(EntryRCX, CL, 20);
  const MedVar Joined = temp(30, 0, 4, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_AND, Joined, EAX, ECX));
  const MedVar Result = reg(1, 2, 8, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, Result, Joined));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Result);
  Block.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Size, 4u);
}

TEST(MedTypePass, AnIntrinsicsOtherOutputsAreDefined) {
  // `cpuid; mov eax, ebx; or eax, ecx; mov al, 1; ret`: CPUID defines EBX
  // and ECX beside EAX (MedOp::IntrinsicOutputs), so the 32-bit result is
  // defined whole.  Taken for values nothing defines, they made the byte
  // write the whole result, as Go's memmove returned `int8_t` where a `rep
  // movsq` left RSI and RDI.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryRAX = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  addLiveIn(Block, EntryRAX);
  const MedVar EAX = reg(5, 1, 4, TRI.IntReturnReg, TheArch);
  const MedVar EBX = reg(6, 1, 4, x86reg::RBX, TheArch);
  const MedVar ECX = reg(7, 1, 4, x86reg::RCX, TheArch);
  const MedVar EDX = reg(8, 1, 4, x86reg::RDX, TheArch);
  MedOp Cpuid;
  Cpuid.Opcode = NdOp::INTRINSIC;
  Cpuid.Output = EAX;
  Cpuid.addInput(MedVar::makeConst(static_cast<uint64_t>(Intrinsic::Cpuid), 2));
  Cpuid.addInput(MedVar::makeConst(0, 4));
  Cpuid.addInput(MedVar::makeConst(0, 4));
  Cpuid.IntrinsicOutputs = {EBX, ECX, EDX};
  Block.Ops.push_back(Cpuid);
  const MedVar Joined = temp(10, 0, 4, TheArch);
  Block.Ops.push_back(binary(NdOp::INT_OR, Joined, EBX, ECX));
  const MedVar RAX = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, RAX, Joined));
  const MedVar AL = reg(2, 1, 1, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, AL, MedVar::makeConst(1, 1)));
  pushByteMerge(Block, RAX, AL, 20, TheArch);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Size, 4u);
}

TEST(MedTypePass, ByteResultOverParameterRegisterKeepsItsWidth) {
  // AArch64 passes and returns in X0: its entry value is an argument.
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  const MedVar EntryX0 = reg(1, 0, 8, TRI.IntReturnReg, TheArch);
  addLiveIn(Block, EntryX0);
  Func.Params.push_back(registerParam(EntryX0));
  const MedVar Low = temp(2, 0, 1, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, Low, MedVar::makeConst(1, 1)));
  pushByteMerge(Block, EntryX0, Low, 10, TheArch);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Size, 8u);
}

/// Two paths into a return block whose XMM0 PHI takes \p EntryArm from the
/// entry path and an 8-byte load from the other.
MedFunc xmm0JoinReturn(bool EntryIsParameter) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(3);
  for (int I = 0; I < 3; ++I)
    Func.Blocks[I].Id = I;
  Func.Blocks[0].Succs = {1, 2};
  Func.Blocks[1].Preds = {0};
  Func.Blocks[1].Succs = {2};
  Func.Blocks[2].Preds = {0, 1};
  const MedVar EntryXMM0 = reg(1, 0, 16, TRI.FPReturnReg, TheArch);
  const MedVar EntryRCX = reg(2, 0, 8, x86reg::RCX, TheArch);
  addLiveIn(Func.Blocks[0], EntryXMM0);
  addLiveIn(Func.Blocks[0], EntryRCX);
  Func.Params.push_back(registerParam(EntryRCX));
  if (EntryIsParameter)
    Func.Params.push_back(registerParam(EntryXMM0));
  const MedVar Loaded = temp(3, 0, 8, TheArch);
  MedOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Output = Loaded;
  Load.addInput(EntryRCX);
  Func.Blocks[1].Ops.push_back(Load);
  const MedVar Widened = reg(1, 1, 16, TRI.FPReturnReg, TheArch);
  Func.Blocks[1].Ops.push_back(unary(NdOp::INT_ZEXT, Widened, Loaded));
  PhiNode Phi;
  Phi.Output = reg(1, 2, 16, TRI.FPReturnReg, TheArch);
  Phi.Args = {{0, EntryXMM0}, {1, Widened}};
  Func.Blocks[2].Phis.push_back(Phi);
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(reg(4, 0, 8, TRI.IntReturnReg, TheArch));
  Func.Blocks[2].Ops.push_back(Return);
  return Func;
}

TEST(MedTypePass, VectorCopyThroughXMM0IsNotAFloatResult) {
  // `movq xmm0, [rcx]; movq [rdx], xmm0` on one path only: the other path
  // leaves XMM0's undefined entry value, so XMM0 carries no result.
  MedFunc Func = xmm0JoinReturn(/*EntryIsParameter=*/false);
  inferMedTypes(Func, Arch::X64);
  ASSERT_TRUE(Func.ReturnType);
  EXPECT_NE(Func.ReturnType->Kind, NdTypeKind::Float);
}

TEST(MedTypePass, FloatArgumentPassedThroughOnOnePathIsAFloatResult) {
  // `n <= 0 ? x : load`: the entry path returns the FP argument itself.
  MedFunc Func = xmm0JoinReturn(/*EntryIsParameter=*/true);
  inferMedTypes(Func, Arch::X64);
  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Float);
  EXPECT_EQ(Func.ReturnType->Size, 8u);
}

TEST(MedTypePass, MergedFloatCallsRequireDefinedScalarBytes) {
  for (unsigned Flow = 0; Flow != 3; ++Flow)
    for (unsigned Input = 0; Input != 8; ++Input) {
      SCOPED_TRACE(Flow);
      SCOPED_TRACE(Input);
      MedFunc Func = xmm0JoinReturn(Input != 1);
      auto &Phi = Func.Blocks[2].Phis.front();
      const MedVar Original = Phi.Args.front().second;
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Output = Phi.Args.back().second;
      Call.CalleeFloatReturnBytes = 8;
      Call.addInput(MedVar::makeConst(0x2000, 8));
      Func.Blocks[1].Ops = {Call};
      if (Input == 2)
        Phi.Args.front().second.Kind = MedVar::Unspecified;
      else if (Input == 3) {
        Phi.ExceptionalEntry = Original;
        Phi.ExceptionalEntry->Kind = MedVar::Unspecified;
      } else if (Input == 4 || Input == 5) {
        MedCallClobber Clobber;
        Clobber.Value = reg(8, 1, 16, x86reg::XMM0, Arch::X64);
        Clobber.PreservedPrefixSize = Input == 4 ? 8 : 4;
        Clobber.PreservedInput = Original;
        Func.CallClobbers.push_back(Clobber);
        Phi.Args.front().second = Clobber.Value;
      }
      if (Input >= 6)
        Func.Params.back().Size = Input == 6 ? 4 : 8;
      // A view of the entry value and a post-merge copy/selection must not
      // hide an undefined predecessor or exceptional entry.
      const MedVar EntryCopy = temp(20, 0, 16, Arch::X64);
      Func.Blocks[0].Ops.push_back(
          unary(NdOp::COPY, EntryCopy, Phi.Args.front().second));
      Phi.Args.front().second = EntryCopy;
      if (Flow) {
        MedOp Copy = unary(NdOp::COPY, reg(1, 3, 16, x86reg::XMM0, Arch::X64),
                           Phi.Output);
        if (Flow == 2) {
          Copy.Opcode = NdOp::SELECT;
          Copy.NumInputs = 0;
          Copy.addInput(reg(21, 0, 1, x86reg::ZF, Arch::X64));
          Copy.addInput(Phi.Output);
          Copy.addInput(MedVar::makeConst(0, 16));
        }
        Func.Blocks[2].Ops.insert(Func.Blocks[2].Ops.begin(), Copy);
      }
      inferMedTypes(Func, Arch::X64);
      ASSERT_TRUE(Func.ReturnType);
      EXPECT_EQ(Func.ReturnType->Kind == NdTypeKind::Float,
                Input == 0 || Input == 4 || Input == 7);
    }
}

TEST(MedTypePass, FloatCallsDefineOnlyTheirDeclaredScalarWidth) {
  for (uint16_t FirstWidth : {4, 8})
    for (bool Reverse : {false, true})
      for (bool SummaryOnly : {false, true}) {
        SCOPED_TRACE(FirstWidth);
        SCOPED_TRACE(Reverse);
        SCOPED_TRACE(SummaryOnly);
        MedFunc Func = xmm0JoinReturn(false);
        auto &Phi = Func.Blocks[2].Phis.front();
        const MedVar First = reg(1, 3, 16, x86reg::XMM0, Arch::X64);
        std::map<va_t, uint16_t> Returns{{0x2000, FirstWidth}, {0x3000, 8}};
        for (unsigned I = 0; I != 2; ++I) {
          MedOp Call;
          Call.Opcode = NdOp::CALL;
          Call.Output = I == 0 ? First : Phi.Args.back().second;
          Call.CalleeFloatReturnBytes = SummaryOnly ? 0
                                        : I == 0    ? FirstWidth
                                                    : 8;
          Call.addInput(MedVar::makeConst(I == 0 ? 0x2000 : 0x3000, 8));
          Func.Blocks[I].Ops = {Call};
        }
        Phi.Args.front().second = First;
        if (Reverse)
          std::reverse(Phi.Args.begin(), Phi.Args.end());
        inferMedTypes(Func, Arch::X64, &Returns);
        ASSERT_TRUE(Func.ReturnType);
        // A scalar float call cannot supply the high bytes of a double
        // merely because both results occupy a sixteen-byte XMM carrier.
        EXPECT_EQ(Func.ReturnType->Kind == NdTypeKind::Float, FirstWidth == 8);
        if (FirstWidth == 8)
          EXPECT_EQ(Func.ReturnType->Size, 8u);
      }
}

TEST(MedTypePass, FloatJoinsPropagateUnknownBytesAroundCycles) {
  for (bool Defined : {false, true})
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Defined);
      SCOPED_TRACE(Reverse);
      MedFunc Func;
      Func.Entry = 0x1000;
      Func.Blocks.resize(5);
      for (int I = 0; I != 5; ++I)
        Func.Blocks[I].Id = I;
      Func.Blocks[0].Succs = {1, 2};
      Func.Blocks[1].Preds = {0, 2};
      Func.Blocks[1].Succs = {2, 3};
      Func.Blocks[2].Preds = {0, 1};
      Func.Blocks[2].Succs = {1, 4};
      Func.Blocks[3].Preds = {1};
      Func.Blocks[4].Preds = {2};
      const MedVar Result = reg(1, 1, 16, x86reg::XMM0, Arch::X64);
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Output = Result;
      Call.CalleeFloatReturnBytes = 8;
      Call.addInput(MedVar::makeConst(0x2000, 8));
      Func.Blocks[0].Ops.push_back(Call);
      MedVar Entry = MedVar::makeConst(0, 16);
      if (!Defined)
        Entry.Kind = MedVar::Unspecified;
      PhiNode First, Second;
      First.Output = reg(1, 2, 16, x86reg::XMM0, Arch::X64);
      Second.Output = reg(1, 3, 16, x86reg::XMM0, Arch::X64);
      First.Args = {{0, Entry}, {2, Second.Output}};
      Second.Args = {{0, Result}, {1, First.Output}};
      if (Reverse) {
        std::reverse(First.Args.begin(), First.Args.end());
        std::reverse(Second.Args.begin(), Second.Args.end());
      }
      Func.Blocks[1].Phis = {First};
      Func.Blocks[2].Phis = {Second};
      for (int I : {3, 4}) {
        Func.Blocks[I].Ops.push_back(
            unary(NdOp::COPY, reg(1, I + 1, 16, x86reg::XMM0, Arch::X64),
                  I == 3 ? First.Output : Second.Output));
        MedOp Return;
        Return.Opcode = NdOp::RETURN;
        Return.addInput(reg(2, 0, 8, x86reg::RAX, Arch::X64));
        Func.Blocks[I].Ops.push_back(Return);
      }
      inferMedTypes(Func, Arch::X64);
      ASSERT_TRUE(Func.ReturnType);
      EXPECT_EQ(Func.ReturnType->Kind == NdTypeKind::Float, Defined);
    }
}

/// How a loop also stores the sum it computes: not at all, as the register
/// that holds it, or as the scalar before that joins the register's rest.
enum class SumStore { None, Register, Scalar };

/// `for (n = 8; n; n--) s = s * a + b;` lowered with the accumulator in
/// XMM0 and the counter in \p CounterReg: the loop block computes both, and
/// the exit block holds only the RETURN.  \p Stored says whether the loop
/// stores the sum too, so that the body reads it.
MedFunc floatLoopWithCounter(uint64_t CounterReg, SumStore Stored) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(3);
  for (int I = 0; I < 3; ++I)
    Func.Blocks[I].Id = I;
  Func.Blocks[0].Succs = {1};
  Func.Blocks[1].Preds = {0, 1};
  Func.Blocks[1].Succs = {1, 2};
  Func.Blocks[2].Preds = {1};
  const MedVar EntryXMM1 = reg(5, 0, 16, x86reg::XMM1, TheArch);
  const MedVar EntryRDI = reg(6, 0, 8, x86reg::RDI, TheArch);
  addLiveIn(Func.Blocks[0], EntryXMM1);
  addLiveIn(Func.Blocks[0], EntryRDI);
  const MedVar Sum0 = reg(1, 1, 16, TRI.FPReturnReg, TheArch);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, Sum0, MedVar::makeConst(0, 16)));
  const MedVar Count0 = reg(2, 1, 4, CounterReg, TheArch);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, Count0, MedVar::makeConst(8, 4)));

  MedBlock &Loop = Func.Blocks[1];
  PhiNode SumPhi;
  SumPhi.Output = reg(1, 2, 16, TRI.FPReturnReg, TheArch);
  const MedVar Sum = reg(1, 3, 16, TRI.FPReturnReg, TheArch);
  SumPhi.Args = {{0, Sum0}, {1, Sum}};
  PhiNode CountPhi;
  CountPhi.Output = reg(2, 2, 4, CounterReg, TheArch);
  const MedVar Count = reg(2, 3, 4, CounterReg, TheArch);
  CountPhi.Args = {{0, Count0}, {1, Count}};
  Loop.Phis = {SumPhi, CountPhi};
  const MedVar Low = temp(10, 0, 8, TheArch);
  Loop.Ops.push_back(
      binary(NdOp::SUBBYTES, Low, SumPhi.Output, MedVar::makeConst(0, 4)));
  const MedVar Addend = temp(11, 0, 8, TheArch);
  Loop.Ops.push_back(
      binary(NdOp::SUBBYTES, Addend, EntryXMM1, MedVar::makeConst(0, 4)));
  const MedVar Added = temp(12, 0, 8, TheArch);
  Loop.Ops.push_back(binary(NdOp::FLOAT_ADD, Added, Low, Addend));
  const MedVar High = temp(13, 0, 8, TheArch);
  Loop.Ops.push_back(
      binary(NdOp::SUBBYTES, High, SumPhi.Output, MedVar::makeConst(8, 4)));
  Loop.Ops.push_back(binary(NdOp::CONCAT, Sum, High, Added));
  if (Stored != SumStore::None) {
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(EntryRDI);
    Store.addInput(Stored == SumStore::Register ? Sum : Added);
    Loop.Ops.push_back(Store);
  }
  Loop.Ops.push_back(
      binary(NdOp::INT_SUB, Count, CountPhi.Output, MedVar::makeConst(1, 4)));
  const MedVar Wide = reg(3, 1, 8, CounterReg, TheArch);
  Loop.Ops.push_back(unary(NdOp::INT_ZEXT, Wide, Count));
  const MedVar More = temp(14, 0, 1, TheArch);
  Loop.Ops.push_back(
      binary(NdOp::INT_NOTEQUAL, More, Count, MedVar::makeConst(0, 4)));
  Loop.Ops.push_back(
      binary(NdOp::COND_BR, MedVar(), MedVar::makeConst(0x1010, 8), More));

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(CounterReg == TRI.IntReturnReg
                      ? Wide
                      : reg(4, 0, 8, TRI.IntReturnReg, TheArch));
  Func.Blocks[2].Ops.push_back(Return);
  return Func;
}

TEST(MedTypePass, AFloatSummedAcrossALoopExitIsTheResult) {
  // The exit block holds only `ret`; the sum reaches it from the loop.
  MedFunc Func = floatLoopWithCounter(x86reg::RCX, SumStore::None);
  inferMedTypes(Func, Arch::X64);
  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Float);
  EXPECT_EQ(Func.ReturnType->Size, 8u);
}

TEST(MedTypePass, ALoopCounterBesideAFloatResultIsNotTheResult) {
  // `dec eax; jne` is the closest write before `ret`, but the branch tests
  // it and nothing else reads the sum: the sum is the result.
  MedFunc Func = floatLoopWithCounter(x86reg::RAX, SumStore::None);
  inferMedTypes(Func, Arch::X64);
  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Float);
  EXPECT_EQ(Func.ReturnType->Size, 8u);
}

TEST(MedTypePass, AFloatTheBodyReadsLeavesABranchTestedIntegerTheResult) {
  // The loop stores the float it computes: a value read before the return
  // is no evidence against the integer the branch tests, which an
  // `int r = g(); if (r) ...; return r;` returns as well.
  for (SumStore Stored : {SumStore::Register, SumStore::Scalar}) {
    SCOPED_TRACE(static_cast<int>(Stored));
    MedFunc Func = floatLoopWithCounter(x86reg::RAX, Stored);
    inferMedTypes(Func, Arch::X64);
    ASSERT_TRUE(Func.ReturnType);
    EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  }
}

TEST(MedTypePass, TheMaximumOfTwoFloatsIsAFloatResult) {
  // `maxsd xmm0, xmm1` selects one of the two operands a float compare
  // ordered and merges it into XMM0's low lane.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;
  const MedVar A = reg(1, 0, 16, x86reg::XMM0, TheArch);
  const MedVar B = reg(2, 0, 16, x86reg::XMM1, TheArch);
  addLiveIn(Block, A);
  addLiveIn(Block, B);
  Func.Params = {registerParam(A), registerParam(B)};
  const MedVar ALow = temp(10, 0, 8, TheArch), BLow = temp(11, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::SUBBYTES, ALow, A, MedVar::makeConst(0, 4)));
  Block.Ops.push_back(binary(NdOp::SUBBYTES, BLow, B, MedVar::makeConst(0, 4)));
  const MedVar Less = temp(12, 0, 1, TheArch);
  Block.Ops.push_back(binary(NdOp::FLOAT_LESS, Less, BLow, ALow));
  MedOp Select;
  Select.Opcode = NdOp::SELECT;
  Select.Output = temp(13, 0, 8, TheArch);
  Select.addInput(Less);
  Select.addInput(ALow);
  Select.addInput(BLow);
  Block.Ops.push_back(Select);
  const MedVar High = temp(14, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::SUBBYTES, High, A, MedVar::makeConst(8, 4)));
  Block.Ops.push_back(binary(NdOp::CONCAT,
                             reg(1, 1, 16, TRI.FPReturnReg, TheArch), High,
                             Select.Output));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(reg(3, 0, 8, TRI.IntReturnReg, TheArch));
  Block.Ops.push_back(Return);
  inferMedTypes(Func, TheArch);
  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Float);
  EXPECT_EQ(Func.ReturnType->Size, 8u);
}

TEST(MedTypePass, X86X87CleanupDoesNotOverrideExplicitIntegerReturn) {
  constexpr Arch TheArch = Arch::X86;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "x87_cleanup_with_integer_return";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const MedVar Scalar = temp(10, 0, 4, TheArch);
  Block.Ops.push_back(binary(NdOp::FLOAT_INT2FLOAT, Scalar,
                             MedVar::makeConst(42, 4),
                             MedVar::makeConst(4, 4)));
  const MedVar Carrier = temp(11, 0, x86reg::FPURegSize, TheArch);
  Block.Ops.push_back(unary(NdOp::FLOAT_FLOAT2FLOAT, Carrier, Scalar));
  const MedVar X87Value = reg(20, 0, x86reg::FPURegSize, x86reg::ST7, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, X87Value, Carrier));

  const MedVar IntResult =
      reg(30, 1, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Block.Ops.push_back(
      unary(NdOp::COPY, IntResult, MedVar::makeConst(0x1234, 4)));

  // `fstp %st(0)` may leave a same-physical-slot x87 COPY after the real EAX
  // result.  That data-identity cleanup is not fresh x87 return evidence.
  const MedVar X87Cleanup =
      reg(20, 1, x86reg::FPURegSize, x86reg::ST7, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, X87Cleanup, X87Value));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(IntResult);
  Block.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, TRI.PointerSize);
  EXPECT_FALSE(Func.FPReturnViaX87);
}

TEST(MedTypePass, AnX87ValueBeforeALoopExitIsNoResult) {
  constexpr Arch TheArch = Arch::X86;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  // The loop writes EAX, then an x87 value the exit block pops before `ret`:
  // the x87 write is closer to the RETURN but holds no result.
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "x87_loop_with_integer_return";
  Func.Blocks.resize(2);
  MedBlock &Body = Func.Blocks[0];
  Body.Id = 0;
  MedBlock &Exit = Func.Blocks[1];
  Exit.Id = 1;
  Exit.Preds = {0};

  const MedVar IntResult =
      reg(30, 1, TRI.PointerSize, TRI.IntReturnReg, TheArch);
  Body.Ops.push_back(
      unary(NdOp::COPY, IntResult, MedVar::makeConst(0x1234, 4)));
  const MedVar Scalar = temp(10, 0, 4, TheArch);
  Body.Ops.push_back(binary(NdOp::FLOAT_INT2FLOAT, Scalar,
                            MedVar::makeConst(42, 4), MedVar::makeConst(4, 4)));
  const MedVar Carrier = temp(11, 0, x86reg::FPURegSize, TheArch);
  Body.Ops.push_back(unary(NdOp::FLOAT_FLOAT2FLOAT, Carrier, Scalar));
  Body.Ops.push_back(unary(NdOp::COPY,
                           reg(20, 0, x86reg::FPURegSize, x86reg::ST7, TheArch),
                           Carrier));

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(IntResult);
  Exit.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, TRI.PointerSize);
  EXPECT_FALSE(Func.FPReturnViaX87);
}

TEST(MedTypePass, AZeroExtendingWriteBeforeALoopExitKeepsTheWholeRegister) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  // `add w0, w17, w16` ends the loop and `ret` stands alone: the 32-bit write
  // zero-extends into x0, which a `long` result returns whole.
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "zero_extended_loop_result";
  Func.Blocks.resize(2);
  MedBlock &Body = Func.Blocks[0];
  Body.Id = 0;
  MedBlock &Exit = Func.Blocks[1];
  Exit.Id = 1;
  Exit.Preds = {0};

  const MedVar Low = reg(30, 1, 4, TRI.IntReturnReg, TheArch);
  Body.Ops.push_back(binary(NdOp::INT_ADD, Low, MedVar::makeConst(1, 4),
                            MedVar::makeConst(2, 4)));
  const MedVar Whole = reg(30, 2, 8, TRI.IntReturnReg, TheArch);
  Body.Ops.push_back(unary(NdOp::INT_ZEXT, Whole, Low));

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Whole);
  Exit.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Int);
  EXPECT_EQ(Func.ReturnType->Size, 8u);
}

TEST(MedTypePass, X86IntermediateX87DoesNotOverrideXMMReturnConvention) {
  constexpr Arch TheArch = Arch::X86;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "x87_intermediate_with_xmm_return";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const MedVar X87Scalar = temp(10, 0, 4, TheArch);
  Block.Ops.push_back(binary(NdOp::FLOAT_INT2FLOAT, X87Scalar,
                             MedVar::makeConst(42, 4),
                             MedVar::makeConst(4, 4)));
  const MedVar X87Carrier = temp(11, 0, x86reg::FPURegSize, TheArch);
  Block.Ops.push_back(unary(NdOp::FLOAT_FLOAT2FLOAT, X87Carrier, X87Scalar));
  const MedVar X87Intermediate =
      reg(20, 0, x86reg::FPURegSize, x86reg::ST7, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, X87Intermediate, X87Carrier));

  const MedVar XMMScalar = temp(12, 0, 8, TheArch);
  Block.Ops.push_back(binary(NdOp::FLOAT_INT2FLOAT, XMMScalar,
                             MedVar::makeConst(7, 4), MedVar::makeConst(8, 4)));
  const MedVar XMMReturn = reg(21, 0, 16, TRI.FPReturnReg, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, XMMReturn, XMMScalar));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(XMMReturn);
  Block.Ops.push_back(Return);

  inferMedTypes(Func, TheArch);

  ASSERT_TRUE(Func.ReturnType);
  EXPECT_EQ(Func.ReturnType->Kind, NdTypeKind::Float);
  EXPECT_EQ(Func.ReturnType->Size, 8u);
  EXPECT_FALSE(Func.FPReturnViaX87);
}

TEST(MedABIPass, ExplicitFloatingStatePreservesOutgoingArguments) {
  constexpr va_t Callee = 0x2000;
  for (Arch A : {Arch::X86, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Stack : {false, true})
        for (Intrinsic Id :
             {Intrinsic::X86ReadMXCSR, Intrinsic::X86WriteMXCSR,
              Intrinsic::X86FPAddState, Intrinsic::X86FPTruncToIntState}) {
          SCOPED_TRACE(static_cast<int>(A));
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(Stack);
          SCOPED_TRACE(static_cast<int>(Id));
          const auto &TRI = getTargetRegInfo(A);
          const auto Layout = TRI.integerArgumentLayout(Format);
          MedFunc F;
          F.Entry = 0x1000;
          F.Blocks.resize(1);
          auto &B = F.Blocks[0];
          B.Id = 0;
          for (size_t I = 0; I < Layout.Registers.size(); ++I)
            B.Ops.push_back(
                unary(NdOp::COPY,
                      reg(100 + I, 1, TRI.PointerSize, Layout.Registers[I], A),
                      MedVar::makeConst(47 + I, TRI.PointerSize)));
          const auto SP = reg(200, 0, TRI.PointerSize, TRI.StackPointer, A);
          addLiveIn(B, SP);
          const auto Address = temp(201, 0, TRI.PointerSize, A);
          B.Ops.push_back(
              binary(NdOp::INT_ADD, Address, SP,
                     MedVar::makeConst(Layout.CallStackBase, TRI.PointerSize)));
          if (Stack)
            B.Ops.push_back(binary(NdOp::STORE, {}, Address,
                                   MedVar::makeConst(99, TRI.PointerSize)));
          MedOp State;
          State.Opcode = NdOp::INTRINSIC;
          State.addInput(MedVar::makeConst(static_cast<uint16_t>(Id), 2));
          if (Id == Intrinsic::X86ReadMXCSR) {
            State.Output = temp(202, 0, 4, A);
          } else if (Id == Intrinsic::X86WriteMXCSR) {
            State.addInput(MedVar::makeConst(0x1f80, 4));
          } else {
            State.Output = temp(202, 0, 8, A);
            State.addInput(MedVar::makeConst(0x3f800000, 4));
            State.addInput(MedVar::makeConst(
                Id == Intrinsic::X86FPAddState ? 0x40000000 : 0x1f80, 4));
            State.addInput(MedVar::makeConst(
                Id == Intrinsic::X86FPAddState ? 0x1f80 : 4, 4));
          }
          B.Ops.push_back(State);
          MedOp Call;
          Call.Opcode = NdOp::CALL;
          Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
          B.Ops.push_back(Call);
          BinaryImage Image;
          Image.Arch = A;
          Image.Format = Format;
          std::map<va_t, int> Registers{
              {Callee, static_cast<int>(Layout.Registers.size())}};
          std::map<va_t, int> Total{{Callee, Registers[Callee] + Stack}};
          recoverCallAbi(F, A, {{Callee, "known_callee"}}, &Image, &Registers,
                         &Total);
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &Args = F.CallInfos.front().Args;
          ASSERT_EQ(Args.size(), Layout.Registers.size() + Stack);
          for (size_t I = 0; I < Args.size(); ++I) {
            ASSERT_TRUE(Args[I].isConst());
            EXPECT_EQ(Args[I].ConstVal,
                      I < Layout.Registers.size() ? 47 + I : 99);
          }
          EXPECT_TRUE(F.Params.empty())
              << "instruction state is not a live-in argument";
        }
}

TEST(MedABIPass, UnprovenIntrinsicStillSeparatesOutgoingArguments) {
  constexpr Arch A = Arch::X64;
  const auto &TRI = getTargetRegInfo(A);
  const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
  constexpr va_t Callee = 0x2000;
  for (unsigned Variant = 0; Variant != 5; ++Variant) {
    SCOPED_TRACE(Variant);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    auto &B = F.Blocks[0];
    B.Id = 0;
    B.Ops.push_back(unary(NdOp::COPY,
                          reg(100, 1, 8, Layout.Registers.front(), A),
                          MedVar::makeConst(47, 8)));
    MedOp State;
    State.Opcode = NdOp::INTRINSIC;
    State.Output =
        temp(202, 0, Variant == 0 ? 8 : 4, Variant == 1 ? Arch::AArch64 : A);
    State.addInput(
        Variant == 2
            ? temp(203, 0, 2, A)
            : MedVar::makeConst(static_cast<uint16_t>(
                                    Variant == 3 ? Intrinsic::None
                                                 : Intrinsic::X86ReadMXCSR) +
                                    (Variant == 4 ? uint64_t{1} << 32 : 0),
                                2));
    B.Ops.push_back(State);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.addInput(MedVar::makeConst(Callee, 8));
    B.Ops.push_back(Call);
    BinaryImage Image;
    Image.Arch = A;
    Image.Format = BinaryFormat::ELF;
    std::map<va_t, int> Registers{{Callee, 1}}, Total{{Callee, 1}};
    recoverCallAbi(F, A, {{Callee, "known_callee"}}, &Image, &Registers,
                   &Total);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    ASSERT_EQ(F.CallInfos.front().Args.size(), 1u);
    EXPECT_FALSE(F.CallInfos.front().Args.front().isConst())
        << "a malformed or foreign instruction cannot preserve the argument";
  }
}

TEST(MedABIPass, CallClobberPhisDoNotInventTrailingArguments) {
  constexpr va_t Callee = 0x5000;
  for (const auto &[A, Format] : {std::pair{Arch::AArch64, BinaryFormat::ELF},
                                  std::pair{Arch::X64, BinaryFormat::ELF},
                                  std::pair{Arch::X64, BinaryFormat::COFF}})
    for (unsigned Contract = 0; Contract != 4; ++Contract)
      for (bool HasValue : {false, true})
        for (bool Loop : {false, true}) {
          SCOPED_TRACE(static_cast<int>(A));
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(Contract);
          SCOPED_TRACE(HasValue);
          SCOPED_TRACE(Loop);
          const auto &TRI = getTargetRegInfo(A);
          const auto Layout = TRI.integerArgumentLayout(Format);
          const auto Arg2 = Layout.Registers[2];
          const auto Bytes = static_cast<uint16_t>(TRI.PointerSize);
          MedFunc F;
          F.Entry = 0x1000;
          F.Blocks.resize(4);
          for (int I = 0; I != 4; ++I)
            F.Blocks[I].Id = I;
          F.Blocks[0].Succs = {1, 2};
          for (int I = 1; I != 3; ++I) {
            auto &B = F.Blocks[I];
            B.Preds = {0};
            B.Succs = {3};
            MedOp Prior;
            Prior.Opcode = NdOp::CALL;
            Prior.CallSiteId = I;
            Prior.addInput(MedVar::makeConst(0x2000 + 0x100 * I, Bytes));
            B.Ops.push_back(Prior);
            const auto Value = reg(20, I, Bytes, Arg2, A);
            if (HasValue && I == 1)
              B.Ops.push_back(
                  unary(NdOp::COPY, Value, MedVar::makeConst(47, Bytes)));
            else
              F.CallClobbers.push_back({Value, static_cast<uint32_t>(I)});
          }
          auto &Join = F.Blocks[3];
          Join.Preds = {1, 2};
          const auto Merged = reg(20, 3, Bytes, Arg2, A);
          PhiNode Phi;
          Phi.Output = Merged;
          Phi.Args = {{1, reg(20, 1, Bytes, Arg2, A)},
                      {2, reg(20, 2, Bytes, Arg2, A)}};
          if (Loop) {
            Join.Preds.push_back(3);
            Join.Succs.push_back(3);
            Phi.Args.emplace_back(3, Merged);
          }
          Join.Phis.push_back(Phi);
          // The helper's proven preservation keeps the PHI's bytes, but
          // does not make those bytes an argument of the later call.
          MedOp Helper;
          Helper.Opcode = NdOp::CALL;
          Helper.CallSiteId = 3;
          Helper.CallPreservedGPRs = ~uint32_t{0};
          Helper.addInput(MedVar::makeConst(0x3000, Bytes));
          Join.Ops.push_back(Helper);
          for (int K = 0; K != 2; ++K)
            Join.Ops.push_back(unary(
                NdOp::COPY, reg(100 + K, 1, Bytes, Layout.Registers[K], A),
                MedVar::makeConst(11 + K, Bytes)));
          // A later established slot still requires the intervening slot;
          // a known fixed arity must also keep its unknown argument.
          if (Contract == 3)
            Join.Ops.push_back(unary(NdOp::COPY,
                                     reg(103, 1, Bytes, Layout.Registers[3], A),
                                     MedVar::makeConst(29, Bytes)));
          MedOp Call;
          Call.Opcode = NdOp::CALL;
          Call.CallSiteId = 4;
          Call.addInput(MedVar::makeConst(Callee, Bytes));
          if (Contract == 1) {
            Call.CalleeRegisterArgs = 2;
            Call.CalleeVariadicFrom = 2;
          }
          Join.Ops.push_back(Call);
          BinaryImage Image;
          Image.Arch = A;
          Image.Format = Format;
          std::map<va_t, int> Arity;
          if (Contract >= 2)
            Arity[Callee] = Contract == 2 ? 3 : 4;
          recoverCallAbi(F, A, {{Callee, "sink"}}, &Image, &Arity, &Arity);
          const auto Found = std::find_if(
              F.CallInfos.begin(), F.CallInfos.end(),
              [&](const auto &Info) { return Info.TargetAddr == Callee; });
          ASSERT_NE(Found, F.CallInfos.end());
          const size_t Expected = Contract == 3                 ? 4
                                  : (Contract == 2 || HasValue) ? 3
                                                                : 2;
          ASSERT_EQ(Found->Args.size(), Expected);
          if (Expected >= 3)
            EXPECT_EQ(Found->Args[2], Merged);
        }
}

TEST(MedABIPass, SysVCallbackDoesNotTakeJoinedEntryScratchAndClobber) {
  constexpr Arch A = Arch::X64;
  const auto &TRI = getTargetRegInfo(A);
  const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
  const auto Third = Layout.Registers[2];
  for (bool RealWrite : {false, true}) {
    SCOPED_TRACE(RealWrite);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = F.Entry + 16 * I;
    }
    F.Blocks[0].Succs = {1, 2};
    for (int I : {1, 2}) {
      F.Blocks[I].Preds = {0};
      F.Blocks[I].Succs = {3};
    }
    // One predecessor carries entry scratch through an empty block. The
    // other carries a call kill. A genuine first definition may also be
    // numbered zero, so a version check alone is not a proof.
    const auto Initial = reg(20, 0, 8, Third, A);
    if (RealWrite)
      F.Blocks[1].Ops.push_back(
          unary(NdOp::COPY, Initial, MedVar::makeConst(29, 8)));
    MedOp Prior;
    Prior.Opcode = NdOp::CALL;
    Prior.CallSiteId = 1;
    Prior.addInput(MedVar::makeConst(0x2000, 8));
    F.Blocks[2].Ops.push_back(Prior);
    const auto Kill = reg(20, 1, 8, Third, A);
    F.CallClobbers.push_back({Kill, 1});
    auto &Join = F.Blocks[3];
    Join.Preds = {1, 2};
    const auto Merged = reg(20, 2, 8, Third, A);
    PhiNode Phi;
    Phi.Output = Merged;
    Phi.Args = {{1, Initial}, {2, Kill}};
    Join.Phis.push_back(Phi);
    for (int K = 0; K < 2; ++K)
      Join.Ops.push_back(unary(NdOp::COPY,
                               reg(100 + K, 1, 8, Layout.Registers[K], A),
                               MedVar::makeConst(11 + K, 8)));
    // A later scratch write makes recovery inspect the gap. It cannot
    // establish a third argument unless that position has a real source.
    Join.Ops.push_back(unary(NdOp::COPY, reg(103, 1, 8, Layout.Registers[3], A),
                             MedVar::makeConst(47, 8)));
    MedOp Call;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.CallSiteId = 2;
    Call.addInput(reg(90, 1, 8, TRI.IntReturnReg, A));
    Join.Ops.push_back(Call);
    BinaryImage Image;
    Image.Arch = A;
    Image.Format = BinaryFormat::ELF;
    recoverCallAbi(F, A, {}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 2u);
    const auto &CI = F.CallInfos.back();
    ASSERT_TRUE(CI.IsIndirect);
    ASSERT_EQ(CI.Args.size(), RealWrite ? 4u : 2u);
    if (RealWrite)
      EXPECT_EQ(CI.Args[2], Merged);
    else
      EXPECT_EQ(CI.LeftoverRegisterArgIdx, 2);
  }
}

TEST(MedABIPass, LoadedSysVCallbackNeedsTheWholeSetupSuffix) {
  constexpr Arch A = Arch::X64;
  const auto &TRI = getTargetRegInfo(A);
  const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
  for (auto [LastWritten, Split] :
       {std::pair{false, false}, {true, false}, {false, true}, {true, true}}) {
    SCOPED_TRACE(Split);
    SCOPED_TRACE(LastWritten);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(5);
    for (int I = 0; I < 5; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = F.Entry + 16 * I;
    }
    F.Blocks[0].Succs = {1, 2};
    for (int I : {1, 2}) {
      F.Blocks[I].Preds = {0};
      F.Blocks[I].Succs = {3};
    }
    MedOp Prior;
    Prior.Opcode = NdOp::CALL;
    Prior.CallSiteId = 1;
    Prior.addInput(MedVar::makeConst(0x2000, 8));
    F.Blocks[2].Ops.push_back(Prior);
    F.Blocks[1].Succs.push_back(4);
    F.Blocks[3].Preds = {1, 2};
    F.Blocks[3].Succs = {4};
    auto &Join = F.Blocks[4];
    Join.Preds = {1, 3};
    // Optional tracing calls leave several consecutive registers with
    // definitions only on the path that skipped tracing.
    for (int I : {1, 2, 3}) {
      auto Word = [&](int Version) {
        return reg(20 + I, Version, 8, Layout.Registers[I], A);
      };
      F.Blocks[1].Ops.push_back(
          unary(NdOp::COPY, Word(1), MedVar::makeConst(40 + I, 8)));
      F.CallClobbers.push_back({Word(2), 1});
      PhiNode Phi;
      Phi.Output = Word(3);
      Phi.Args = {{1, Word(1)}, {2, Word(2)}};
      F.Blocks[3].Phis.push_back(Phi);
      Phi.Output = Word(4);
      Phi.Args = {{1, Word(1)}, {3, Word(3)}};
      Join.Phis.push_back(Phi);
    }
    Join.Ops.push_back(unary(NdOp::COPY, reg(30, 1, 8, Layout.Registers[0], A),
                             MedVar::makeConst(7, 8)));
    if (LastWritten)
      Join.Ops.push_back(unary(NdOp::COPY,
                               reg(31, 1, 8, Layout.Registers[3], A),
                               MedVar::makeConst(47, 8)));
    auto Target = reg(90, 1, 8, TRI.IntReturnReg, A);
    Join.Ops.push_back(unary(NdOp::LOAD, Target, temp(91, 0, 8, A)));
    MedOp Call;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.CallSiteId = 2;
    Call.addInput(Target);
    // A checked target can fall through to a separate call block.
    if (Split) {
      Join.Succs = {5};
      auto &Continue = F.Blocks.emplace_back();
      Continue.Id = 5;
      Continue.StartAddr = F.Entry + 80;
      Continue.Preds = {4};
    }
    F.Blocks.back().Ops.push_back(Call);
    BinaryImage Image;
    Image.Arch = A;
    Image.Format = BinaryFormat::ELF;
    recoverCallAbi(F, A, {}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 2u);
    const auto &CI = F.CallInfos.back();
    ASSERT_TRUE(CI.IsIndirect);
    EXPECT_EQ(CI.Args.size(), LastWritten ? 4u : 1u);
  }
}

TEST(MedABIPass, DirectCallUsesWidestEquallySeededArgumentPhi) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  const uint64_t Arg2 = TRI.IntParamRegs[2];

  MedVar NarrowSeed = reg(20, 0, 4, Arg2, TheArch);
  MedVar NarrowBackedge = reg(20, 1, 4, Arg2, TheArch);
  MedVar NarrowPhi = reg(20, 2, 4, Arg2, TheArch);
  MedVar WideSeed = reg(21, 0, TRI.PointerSize, Arg2, TheArch);
  MedVar WideBackedge = reg(21, 1, TRI.PointerSize, Arg2, TheArch);
  MedVar WidePhi = reg(21, 2, TRI.PointerSize, Arg2, TheArch);

  // Keep the narrow alias first: argument recovery must be semantic, not
  // dependent on the PHI insertion order.
  MedFunc Func = recoverDirectCallWithArgumentPhis(
      TheArch, 2, {NarrowSeed, WideSeed},
      {{NarrowPhi, {{0, NarrowSeed}, {1, NarrowBackedge}}},
       {WidePhi, {{0, WideSeed}, {1, WideBackedge}}}});

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 3u);
  EXPECT_EQ(Func.CallInfos[0].Args[2], WidePhi);
  EXPECT_EQ(Func.CallInfos[0].Args[2].Size, TRI.PointerSize);
}

TEST(MedABIPass, DirectCallPhiAliasSelectionIsSharedAcrossRegisterAbis) {
  for (Arch TheArch : {Arch::AArch64, Arch::ARM, Arch::X64, Arch::X86}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
    ASSERT_GE(TRI.IntParamRegs.size(), 2u);
    const uint64_t Arg1 = TRI.IntParamRegs[1];
    const uint16_t NarrowSize = TRI.PointerSize / 2;

    MedVar NarrowSeed = reg(20, 0, NarrowSize, Arg1, TheArch);
    MedVar NarrowBackedge = reg(20, 1, NarrowSize, Arg1, TheArch);
    MedVar NarrowPhi = reg(20, 2, NarrowSize, Arg1, TheArch);
    MedVar WideSeed = reg(21, 0, TRI.PointerSize, Arg1, TheArch);
    MedVar WideBackedge = reg(21, 1, TRI.PointerSize, Arg1, TheArch);
    MedVar WidePhi = reg(21, 2, TRI.PointerSize, Arg1, TheArch);

    MedFunc Func = recoverDirectCallWithArgumentPhis(
        TheArch, 1, {NarrowSeed, WideSeed},
        {{NarrowPhi, {{0, NarrowSeed}, {1, NarrowBackedge}}},
         {WidePhi, {{0, WideSeed}, {1, WideBackedge}}}});

    ASSERT_EQ(Func.CallInfos.size(), 1u);
    ASSERT_EQ(Func.CallInfos[0].Args.size(), 2u);
    EXPECT_EQ(Func.CallInfos[0].Args[1], WidePhi);
    EXPECT_EQ(Func.CallInfos[0].Args[1].Size, TRI.PointerSize);
  }
}

TEST(MedABIPass, InBlockConstantArgumentOverridesLoopPhi) {
  constexpr va_t Callee = 0x2000;
  for (Arch TheArch : {Arch::ARM, Arch::AArch64, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
    ASSERT_GE(TRI.IntParamRegs.size(), 3u);

    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Name = "constant_call_argument_in_loop";
    Func.Blocks.resize(2);
    Func.Blocks[0].Id = 0;
    Func.Blocks[0].Succs = {1};

    MedBlock &Loop = Func.Blocks[1];
    Loop.Id = 1;
    Loop.Preds = {0, 1};
    Loop.Succs = {1};
    const uint64_t Arg2 = TRI.IntParamRegs[2];
    Loop.Phis.push_back({reg(20, 2, TRI.PointerSize, Arg2, TheArch),
                         {{0, reg(20, 0, TRI.PointerSize, Arg2, TheArch)},
                          {1, reg(20, 1, TRI.PointerSize, Arg2, TheArch)}}});
    for (int K = 0; K < 3; ++K) {
      Loop.Ops.push_back(
          unary(NdOp::COPY,
                reg(100 + K, 0, TRI.PointerSize, TRI.IntParamRegs[K], TheArch),
                MedVar::makeConst(K == 2   ? 160
                                  : K == 0 ? 1
                                           : 0,
                                  TRI.PointerSize)));
    }

    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Output = reg(300, 0, TRI.PointerSize, TRI.IntReturnReg, TheArch);
    Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
    Loop.Ops.push_back(Call);

    const std::map<va_t, std::string> Names{{Callee, "known_callee"}};
    std::map<va_t, int> RegArity{{Callee, 3}};
    std::map<va_t, int> TotalArity{{Callee, 3}};
    recoverCallAbi(Func, TheArch, Names, nullptr, &RegArity, &TotalArity);

    ASSERT_EQ(Func.CallInfos.size(), 1u);
    ASSERT_EQ(Func.CallInfos[0].Args.size(), 3u);
    EXPECT_TRUE(Func.CallInfos[0].Args[2].isConst());
    EXPECT_EQ(Func.CallInfos[0].Args[2].ConstVal, 160u);
  }
}

TEST(MedABIPass, DirectCallPrefersSeededArgumentPhiOverWiderUndefPhi) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  const uint64_t Arg2 = TRI.IntParamRegs[2];

  MedVar NarrowSeed = reg(20, 0, 4, Arg2, TheArch);
  MedVar NarrowBackedge = reg(20, 1, 4, Arg2, TheArch);
  MedVar NarrowPhi = reg(20, 2, 4, Arg2, TheArch);
  MedVar WideUndef = reg(21, 0, TRI.PointerSize, Arg2, TheArch);
  MedVar WideBackedge = reg(21, 1, TRI.PointerSize, Arg2, TheArch);
  MedVar WidePhi = reg(21, 2, TRI.PointerSize, Arg2, TheArch);

  // Keep the unsafe wide alias first to prove that an entry-defined narrow
  // value wins over a wider view that is undef on the first iteration.
  MedFunc Func = recoverDirectCallWithArgumentPhis(
      TheArch, 2, {NarrowSeed},
      {{WidePhi, {{0, WideUndef}, {1, WideBackedge}}},
       {NarrowPhi, {{0, NarrowSeed}, {1, NarrowBackedge}}}});

  ASSERT_EQ(Func.CallInfos.size(), 1u);
  ASSERT_EQ(Func.CallInfos[0].Args.size(), 3u);
  EXPECT_EQ(Func.CallInfos[0].Args[2], NarrowPhi);
  EXPECT_EQ(Func.CallInfos[0].Args[2].Size, 4u);
}

TEST(LowToMedCallReturnFP, DoesNotCrossCallClobber) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "fp_return_call_barrier";

  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  Block.EndAddr = 0x1018;

  const NdVar WideFP = NdVar::reg(x86reg::XMM0, 16);
  LowOp Seed;
  Seed.Opcode = NdOp::COPY;
  Seed.Addr = 0x1000;
  Seed.Output = WideFP;
  Seed.addInput(WideFP);
  Block.Ops.push_back(Seed);

  auto makeCall = [](va_t Addr, va_t Target) {
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Addr;
    Call.Output = NdVar::reg(x86reg::RAX, 8);
    Call.addInput(NdVar::cst(Target, 8));
    return Call;
  };
  Block.Ops.push_back(makeCall(0x1004, 0x2000));
  Block.Ops.push_back(makeCall(0x1008, 0x3000));

  LowOp ReadSecondResult;
  ReadSecondResult.Opcode = NdOp::COPY;
  ReadSecondResult.Addr = 0x100c;
  ReadSecondResult.Output = NdVar::tmp(0x4000, 8);
  ReadSecondResult.addInput(NdVar::reg(x86reg::XMM0, 8));
  Block.Ops.push_back(ReadSecondResult);

  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1010;
  Return.addInput(ReadSecondResult.Output);
  Block.Ops.push_back(Return);
  Low.Blocks.push_back(std::move(Block));

  MedFunc Med = LowToMedConverter().convert(Low, TheArch);
  ASSERT_EQ(Med.Blocks.size(), 1u);
  std::vector<const MedOp *> Calls;
  for (const MedOp &Op : Med.Blocks.front().Ops)
    if (Op.Opcode == NdOp::CALL)
      Calls.push_back(&Op);
  ASSERT_EQ(Calls.size(), 2u);
  EXPECT_EQ(Calls[0]->Output.RegOff, TRI.IntReturnReg);
  EXPECT_EQ(Calls[1]->Output.RegOff, TRI.FPReturnReg);
}

TEST(LowToMedCallReturnStruct, SubRegisterViewIsNotAReturnField) {
  // `call fd; ucomisd xmm0,xmm1`: the lowering narrows the RAX the call
  // defines into its EAX view, but nothing reads that view.  XMM0 is the only
  // consumed return register, so the call returns a double in XMM0, not a
  // {RAX, XMM0} aggregate that would put the result's upper half in XMM0.
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "fp_return_with_integer_view";

  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  Block.EndAddr = 0x1010;

  const NdVar WideFP = NdVar::reg(x86reg::XMM0, 16);
  LowOp Seed;
  Seed.Opcode = NdOp::COPY;
  Seed.Addr = 0x1000;
  Seed.Output = WideFP;
  Seed.addInput(WideFP);
  Block.Ops.push_back(Seed);

  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1004;
  Call.Output = NdVar::reg(x86reg::RAX, 8);
  Call.addInput(NdVar::cst(0x2000, 8));
  Block.Ops.push_back(Call);

  LowOp View;
  View.Opcode = NdOp::SUBBYTES;
  View.Addr = 0x1004;
  View.Output = NdVar::reg(x86reg::RAX, 4);
  View.addInput(NdVar::reg(x86reg::RAX, 8));
  View.addInput(NdVar::cst(0, 4));
  Block.Ops.push_back(View);

  LowOp ReadResult;
  ReadResult.Opcode = NdOp::COPY;
  ReadResult.Addr = 0x1008;
  ReadResult.Output = NdVar::tmp(0x4000, 8);
  ReadResult.addInput(NdVar::reg(x86reg::XMM0, 8));
  Block.Ops.push_back(ReadResult);

  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x100c;
  Return.addInput(ReadResult.Output);
  Block.Ops.push_back(Return);
  Low.Blocks.push_back(std::move(Block));

  MedFunc Med = LowToMedConverter().convert(Low, TheArch);
  ASSERT_EQ(Med.Blocks.size(), 1u);
  const MedOp *CallOp = nullptr;
  for (const MedOp &Op : Med.Blocks.front().Ops)
    if (Op.Opcode == NdOp::CALL)
      CallOp = &Op;
  ASSERT_NE(CallOp, nullptr);
  EXPECT_EQ(CallOp->Output.Kind, MedVar::Reg);
  EXPECT_EQ(CallOp->Output.RegOff, TRI.FPReturnReg);
}

TEST(LowToMedCallReturnStruct, FieldCoversEveryByteTheCallerReads) {
  // `call mk3; mov ecx, eax; shr rax, 32; lea edx, [rdx+rdx*4]`: a
  // struct{int a,b,c} returned in RAX:RDX.  The first read of RAX takes only
  // its EAX view, but `shr rax, 32` reads field b from the upper half, so the
  // RAX field must stay eight bytes wide.
  constexpr Arch TheArch = Arch::X64;
  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "struct_return_with_narrow_first_read";

  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  Block.EndAddr = 0x1020;

  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1000;
  Call.Output = NdVar::reg(x86reg::RAX, 8);
  Call.addInput(NdVar::cst(0x2000, 8));
  Block.Ops.push_back(Call);

  LowOp View;
  View.Opcode = NdOp::SUBBYTES;
  View.Addr = 0x1000;
  View.Output = NdVar::reg(x86reg::RAX, 4);
  View.addInput(NdVar::reg(x86reg::RAX, 8));
  View.addInput(NdVar::cst(0, 4));
  Block.Ops.push_back(View);

  LowOp ReadA;
  ReadA.Opcode = NdOp::COPY;
  ReadA.Addr = 0x1004;
  ReadA.Output = NdVar::reg(x86reg::RCX, 4);
  ReadA.addInput(NdVar::reg(x86reg::RAX, 4));
  Block.Ops.push_back(ReadA);

  LowOp ReadB;
  ReadB.Opcode = NdOp::INT_RIGHT;
  ReadB.Addr = 0x1008;
  ReadB.Output = NdVar::tmp(0x4000, 8);
  ReadB.addInput(NdVar::reg(x86reg::RAX, 8));
  ReadB.addInput(NdVar::cst(32, 8));
  Block.Ops.push_back(ReadB);

  LowOp ReadC;
  ReadC.Opcode = NdOp::INT_ADD;
  ReadC.Addr = 0x100c;
  ReadC.Output = NdVar::tmp(0x4008, 4);
  ReadC.addInput(NdVar::reg(x86reg::RDX, 4));
  ReadC.addInput(NdVar::reg(x86reg::RCX, 4));
  Block.Ops.push_back(ReadC);

  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1010;
  Return.addInput(ReadC.Output);
  Block.Ops.push_back(Return);
  Low.Blocks.push_back(std::move(Block));

  MedFunc Med = LowToMedConverter().convert(Low, TheArch);
  ASSERT_EQ(Med.Blocks.size(), 1u);
  const auto &Ops = Med.Blocks.front().Ops;
  const auto CallIt = std::find_if(Ops.begin(), Ops.end(), [](const MedOp &Op) {
    return Op.Opcode == NdOp::CALL;
  });
  ASSERT_NE(CallIt, Ops.end());
  ASSERT_EQ(CallIt->Output.Kind, MedVar::Temp);
  ASSERT_NE(std::next(CallIt), Ops.end());
  const MedOp &First = *std::next(CallIt);
  EXPECT_EQ(First.Opcode, NdOp::SUBBYTES);
  EXPECT_EQ(First.Output.RegOff, x86reg::RAX);
  EXPECT_EQ(First.Output.Size, 8u);
}

TEST(MedCallAbi, ExactVectorReturnFeedsFollowingFPCall) {
  constexpr Arch TheArch = Arch::X64;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  ASSERT_GE(TRI.FPParamRegs.size(), 2u);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "fp_return_chain";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const MedVar InitialFP0 = reg(10, 0, 16, TRI.FPParamRegs[0], TheArch);
  const MedVar InitialFP1 = reg(11, 0, 16, TRI.FPParamRegs[1], TheArch);
  addLiveIn(Block, InitialFP0);
  addLiveIn(Block, InitialFP1);

  MedOp FirstCall;
  FirstCall.Opcode = NdOp::CALL;
  FirstCall.Addr = 0x1004;
  FirstCall.CallSiteId = 1;
  FirstCall.Output = reg(20, 1, 8, TRI.IntReturnReg, TheArch);
  FirstCall.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  Block.Ops.push_back(FirstCall);
  const MedVar FirstFPResult = reg(10, 1, 16, TRI.FPReturnReg, TheArch);
  const MedVar FirstTooNarrow = reg(12, 1, 4, TRI.FPReturnReg, TheArch);
  const MedVar FirstTooWide = reg(13, 1, 32, TRI.FPReturnReg, TheArch);
  Func.CallClobbers.push_back({FirstTooNarrow, FirstCall.CallSiteId});
  Func.CallClobbers.push_back({FirstTooWide, FirstCall.CallSiteId});
  Func.CallClobbers.push_back({FirstFPResult, FirstCall.CallSiteId});

  const MedVar SecondFP1 = reg(11, 1, 16, TRI.FPParamRegs[1], TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, SecondFP1, InitialFP1));

  MedOp SecondCall;
  SecondCall.Opcode = NdOp::CALL;
  SecondCall.Addr = 0x1008;
  SecondCall.CallSiteId = 2;
  SecondCall.Output = reg(20, 2, 8, TRI.IntReturnReg, TheArch);
  SecondCall.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  Block.Ops.push_back(SecondCall);
  const MedVar SecondFPResult = reg(10, 2, 16, TRI.FPReturnReg, TheArch);
  Func.CallClobbers.push_back({SecondFPResult, SecondCall.CallSiteId});

  const std::map<va_t, std::string> Names{{Callee, "fp_callee"}};
  const std::map<va_t, int> FPArity{{Callee, 2}};
  const std::map<va_t, uint16_t> FPReturnSize{{Callee, 8}};
  const std::map<va_t, std::vector<uint64_t>> FPRegs{
      {Callee, {TRI.FPParamRegs[0], TRI.FPParamRegs[1]}}};
  recoverCallAbi(Func, TheArch, Names, nullptr, nullptr, nullptr, &FPArity,
                 &FPReturnSize, &FPRegs);

  ASSERT_EQ(Func.CallInfos.size(), 2u);
  ASSERT_EQ(Func.CallInfos[1].Args.size(), 2u);
  EXPECT_EQ(Func.CallInfos[1].Args[0], FirstFPResult);
  EXPECT_EQ(Func.Blocks[0].Ops[2].Output, FirstFPResult);
  EXPECT_EQ(Func.Blocks[0].Ops[4].Output, SecondFPResult);
  ASSERT_EQ(Func.CallClobbers.size(), 2u);
  EXPECT_NE(std::find_if(Func.CallClobbers.begin(), Func.CallClobbers.end(),
                         [&](const MedCallClobber &C) {
                           return C.Value == FirstTooNarrow;
                         }),
            Func.CallClobbers.end());
  EXPECT_NE(std::find_if(Func.CallClobbers.begin(), Func.CallClobbers.end(),
                         [&](const MedCallClobber &C) {
                           return C.Value == FirstTooWide;
                         }),
            Func.CallClobbers.end());
  EXPECT_TRUE(verifyMedFunc(Func, "test-exact-vector-return-chain"));
}

TEST(MedCallAbi, ExactVectorReturnReplacesFalseWideIntegerPair) {
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "fp_return_over_false_wide_pair";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const MedVar FalseWide = temp(20, 1, 8, TheArch);
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1004;
  Call.CallSiteId = 1;
  Call.Output = FalseWide;
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  Block.Ops.push_back(Call);

  MedOp Low = binary(NdOp::SUBBYTES,
                     reg(21, 1, TRI.PointerSize, TRI.IntReturnReg, TheArch),
                     FalseWide, MedVar::makeConst(0, TRI.PointerSize));
  Low.Addr = Call.Addr;
  Block.Ops.push_back(Low);
  MedOp High = binary(
      NdOp::SUBBYTES, reg(22, 1, TRI.PointerSize, TRI.IntReturnReg2, TheArch),
      FalseWide, MedVar::makeConst(TRI.PointerSize, TRI.PointerSize));
  High.Addr = Call.Addr;
  Block.Ops.push_back(High);

  const MedVar FPResult = reg(10, 1, 16, TRI.FPReturnReg, TheArch);
  Func.CallClobbers.push_back({FPResult, Call.CallSiteId});

  const std::map<va_t, std::string> Names{{Callee, "fp_callee"}};
  const std::map<va_t, uint16_t> FPReturnSize{{Callee, 8}};
  recoverCallAbi(Func, TheArch, Names, nullptr, nullptr, nullptr, nullptr,
                 &FPReturnSize);

  ASSERT_EQ(Block.Ops.size(), 1u);
  EXPECT_EQ(Block.Ops[0].Output, FPResult);
  EXPECT_TRUE(Func.CallClobbers.empty());
  EXPECT_TRUE(verifyMedFunc(Func, "test-exact-vector-over-false-wide-pair"));
}

namespace {

/// An i386 call to \p Callee whose result LowToMed split into a false EDX:EAX
/// pair.  Register DCE already removed the unread EAX half; the EDX half
/// survives because the following internal call may take EDX as a regparm
/// argument, and \p ReadsHigh stores it to keep a reader.  \p ReadsWhole adds
/// a reader of the whole 64-bit temp.
MedFunc falseWideHalfCall(va_t Callee, bool ReadsHigh, bool ReadsWhole) {
  constexpr Arch TheArch = Arch::X86;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "fp_return_over_partial_false_wide_pair";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const MedVar FalseWide = temp(20, 1, 8, TheArch);
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1004;
  Call.CallSiteId = 1;
  Call.Output = FalseWide;
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  Block.Ops.push_back(Call);

  const MedVar HighHalf =
      reg(22, 1, TRI.PointerSize, TRI.IntReturnReg2, TheArch);
  MedOp High = binary(NdOp::SUBBYTES, HighHalf, FalseWide,
                      MedVar::makeConst(TRI.PointerSize, TRI.PointerSize));
  High.Addr = Call.Addr;
  Block.Ops.push_back(High);

  auto store = [&](const MedVar &Value) {
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.Addr = 0x1008;
    Store.addInput(MedVar::makeConst(0x5000, TRI.PointerSize));
    Store.addInput(Value);
    Block.Ops.push_back(Store);
  };
  if (ReadsHigh)
    store(HighHalf);
  if (ReadsWhole)
    store(FalseWide);

  Func.CallClobbers.push_back(
      {reg(10, 1, 16, TRI.FPReturnReg, TheArch), Call.CallSiteId});
  return Func;
}

} // namespace

TEST(MedCallAbi, ExactVectorReturnReplacesAPartialFalseWideIntegerPair) {
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func = falseWideHalfCall(Callee, /*ReadsHigh=*/true,
                                   /*ReadsWhole=*/false);
  const MedVar FPResult = Func.CallClobbers.front().Value;
  const MedVar HighHalf = Func.Blocks[0].Ops[1].Output;

  const std::map<va_t, std::string> Names{{Callee, "fp_callee"}};
  const std::map<va_t, uint16_t> FPReturnSize{{Callee, 8}};
  recoverCallAbi(Func, TheArch, Names, nullptr, nullptr, nullptr, nullptr,
                 &FPReturnSize);

  const MedBlock &Block = Func.Blocks[0];
  ASSERT_EQ(Block.Ops.size(), 2u);
  EXPECT_EQ(Block.Ops[0].Output, FPResult);
  EXPECT_EQ(Block.Ops[1].Opcode, NdOp::STORE);
  // The surviving reader now sees EDX as the call leaves it: clobbered.
  ASSERT_EQ(Func.CallClobbers.size(), 1u);
  EXPECT_EQ(Func.CallClobbers[0].Value, HighHalf);
  EXPECT_EQ(Func.CallClobbers[0].Value.RegOff, TRI.IntReturnReg2);
  EXPECT_EQ(Func.CallClobbers[0].CallSiteId, Block.Ops[0].CallSiteId);
  EXPECT_TRUE(verifyMedFunc(Func, "test-exact-vector-over-partial-wide-pair"));
}

TEST(MedCallAbi, ExactVectorReturnKeepsAWideResultWithAnotherReader) {
  constexpr Arch TheArch = Arch::X86;
  constexpr va_t Callee = 0x2000;
  MedFunc Func = falseWideHalfCall(Callee, /*ReadsHigh=*/false,
                                   /*ReadsWhole=*/true);
  const MedVar FalseWide = Func.Blocks[0].Ops[0].Output;

  const std::map<va_t, std::string> Names{{Callee, "fp_callee"}};
  const std::map<va_t, uint16_t> FPReturnSize{{Callee, 8}};
  recoverCallAbi(Func, TheArch, Names, nullptr, nullptr, nullptr, nullptr,
                 &FPReturnSize);

  const MedBlock &Block = Func.Blocks[0];
  ASSERT_EQ(Block.Ops.size(), 3u);
  EXPECT_EQ(Block.Ops[0].Output, FalseWide);
  EXPECT_EQ(Block.Ops[1].Opcode, NdOp::SUBBYTES);
  ASSERT_EQ(Func.CallClobbers.size(), 1u);
}

TEST(MedCallAbi, IntegerReturnKeepsFPCallClobber) {
  constexpr Arch TheArch = Arch::X64;
  constexpr va_t Callee = 0x3000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "integer_return_with_fp_clobber";
  Func.Blocks.resize(1);
  Func.Blocks[0].Id = 0;

  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1000;
  Call.CallSiteId = 1;
  Call.Output = reg(20, 1, 8, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(Callee, TRI.PointerSize));
  Func.Blocks[0].Ops.push_back(Call);
  const MedVar FPClobber = reg(10, 1, 16, TRI.FPReturnReg, TheArch);
  Func.CallClobbers.push_back({FPClobber, Call.CallSiteId});

  const std::map<va_t, std::string> Names{{Callee, "integer_callee"}};
  const std::map<va_t, uint16_t> FPReturnSize{{Callee, 0}};
  recoverCallAbi(Func, TheArch, Names, nullptr, nullptr, nullptr, nullptr,
                 &FPReturnSize);

  EXPECT_EQ(Func.Blocks[0].Ops[0].Output.RegOff, TRI.IntReturnReg);
  ASSERT_EQ(Func.CallClobbers.size(), 1u);
  EXPECT_EQ(Func.CallClobbers[0].Value, FPClobber);
  EXPECT_TRUE(verifyMedFunc(Func, "test-integer-return-fp-clobber"));
}

TEST(MedVerifier, AcceptsImplicitCallClobberDefinition) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Blocks.resize(1);
  Func.Blocks[0].Id = 0;
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.CallSiteId = 1;
  Call.Output = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(0x1000, TRI.PointerSize));
  Func.Blocks[0].Ops.push_back(Call);
  MedVar Clobber = reg(2, 1, 8, TRI.IntParamRegs[1], TheArch);
  Func.CallClobbers.push_back({Clobber, 1});
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, temp(3, 1, 8, TheArch), Clobber));

  EXPECT_TRUE(verifyMedFunc(Func, "test-call-clobber"));
}

TEST(MedVerifier, AcceptsPartiallyPreservedCallClobber) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  uint64_t Q9 = TRI.VecRegBase + 9 * TRI.VecRegStride;
  MedVar Preserved = reg(2, 0, 16, Q9, TheArch);
  MedVar Clobber = reg(2, 1, 16, Q9, TheArch);

  MedFunc Func;
  Func.Blocks.resize(1);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Ops.push_back(unary(NdOp::COPY, Preserved, Preserved));
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.CallSiteId = 1;
  Call.Output = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(0x1000, TRI.PointerSize));
  Func.Blocks[0].Ops.push_back(Call);
  Func.CallClobbers.push_back({Clobber, 1, Preserved, 8});
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, temp(3, 1, 16, TheArch), Clobber));

  EXPECT_TRUE(verifyMedFunc(Func, "test-partial-call-clobber"));
}

TEST(LowToMedSSA, VerifiesDisconnectedControlFlowComponents) {
  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "disconnected_cfg";
  Low.Blocks.resize(2);

  Low.Blocks[0].Id = 0;
  Low.Blocks[0].StartAddr = 0x1000;
  Low.Blocks[0].EndAddr = 0x1002;
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1000;
  Call.Output = NdVar::reg(x86reg::RAX, 8);
  Call.addInput(NdVar::cst(0x2000, 8));
  Low.Blocks[0].Ops.push_back(Call);
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1001;
  Return.addInput(NdVar::reg(x86reg::RAX, 8));
  Low.Blocks[0].Ops.push_back(Return);

  Low.Blocks[1].Id = 1;
  Low.Blocks[1].StartAddr = 0x1100;
  Low.Blocks[1].EndAddr = 0x1102;
  LowOp DefineCallerSaved;
  DefineCallerSaved.Opcode = NdOp::COPY;
  DefineCallerSaved.Addr = 0x1100;
  DefineCallerSaved.Output = NdVar::reg(x86reg::RCX, 8);
  DefineCallerSaved.addInput(NdVar::cst(7, 8));
  Low.Blocks[1].Ops.push_back(DefineCallerSaved);
  LowOp DetachedReturn;
  DetachedReturn.Opcode = NdOp::RETURN;
  DetachedReturn.Addr = 0x1101;
  DetachedReturn.addInput(NdVar::reg(x86reg::RCX, 8));
  Low.Blocks[1].Ops.push_back(DetachedReturn);

  MedFunc Med = LowToMedConverter().convert(Low, Arch::X64);
  EXPECT_TRUE(verifyMedFunc(Med, "test-disconnected-cfg"));
}

TEST(LowToMedX86CallingConv,
     StackAddressExtensionDoesNotCreateMutableParameterHome) {
  constexpr Arch TheArch = Arch::X86;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "extended_stack_parameter_address";
  Low.Blocks.resize(1);
  LowBlock &Block = Low.Blocks[0];
  Block.Id = 0;
  Block.StartAddr = 0x1000;
  Block.EndAddr = 0x1004;

  NdVar Address32 = NdVar::tmp(1, TRI.PointerSize);
  LowOp Add;
  Add.Opcode = NdOp::INT_ADD;
  Add.Addr = 0x1000;
  Add.Output = Address32;
  Add.addInput(NdVar::reg(TRI.StackPointer, TRI.PointerSize));
  Add.addInput(NdVar::cst(4, TRI.PointerSize));
  Block.Ops.push_back(Add);

  NdVar Address64 = NdVar::tmp(2, 8);
  LowOp Extend;
  Extend.Opcode = NdOp::INT_ZEXT;
  Extend.Addr = 0x1001;
  Extend.Output = Address64;
  Extend.addInput(Address32);
  Block.Ops.push_back(Extend);

  NdVar Value = NdVar::tmp(3, 4);
  LowOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Addr = 0x1002;
  Load.Output = Value;
  Load.addInput(Address64);
  Block.Ops.push_back(Load);

  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1003;
  Return.addInput(Value);
  Block.Ops.push_back(Return);

  MedFunc Med = LowToMedConverter().convert(Low, TheArch);
  ASSERT_EQ(Med.Params.size(), 1u);
  EXPECT_EQ(Med.Params[0].Kind, MedVar::Param);
  EXPECT_EQ(Med.Params[0].Id, 0);
  EXPECT_EQ(Med.Params[0].RegOff, kNoParamReg);
  EXPECT_TRUE(Med.MutableStackParamHomes.empty());

  bool SawParameterUse = false;
  for (const MedBlock &MedBlock : Med.Blocks)
    for (const MedOp &Op : MedBlock.Ops) {
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        SawParameterUse |=
            Op.Inputs[I].Kind == MedVar::Param && Op.Inputs[I].Id == 0;
      EXPECT_NE(Op.Opcode, NdOp::LOAD);
    }
  EXPECT_TRUE(SawParameterUse);
  EXPECT_TRUE(verifyMedFunc(Med, "test-extended-stack-parameter-address"));
}

MedFunc convertX86PartialLaneStackArgument() {
  constexpr Arch TheArch = Arch::X86;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "partial_lane_cdecl_scratch";
  Low.Blocks.resize(1);
  LowBlock &Block = Low.Blocks[0];
  Block.Id = 0;
  Block.StartAddr = 0x1000;
  Block.EndAddr = 0x1007;

  LowOp LiveIn;
  LiveIn.Opcode = NdOp::COPY;
  LiveIn.Addr = 0x1000;
  LiveIn.Output = NdVar::reg(x86reg::RCX, TRI.PointerSize);
  LiveIn.addInput(NdVar::reg(x86reg::RCX, TRI.PointerSize));
  Block.Ops.push_back(LiveIn);

  NdVar Address = NdVar::tmp(1, TRI.PointerSize);
  LowOp AddAddress;
  AddAddress.Opcode = NdOp::INT_ADD;
  AddAddress.Addr = 0x1001;
  AddAddress.Output = Address;
  AddAddress.addInput(NdVar::reg(TRI.StackPointer, TRI.PointerSize));
  AddAddress.addInput(NdVar::cst(TRI.PointerSize, TRI.PointerSize));
  Block.Ops.push_back(AddAddress);

  NdVar StackArgument = NdVar::tmp(2, TRI.PointerSize);
  LowOp LoadArgument;
  LoadArgument.Opcode = NdOp::LOAD;
  LoadArgument.Addr = 0x1002;
  LoadArgument.Output = StackArgument;
  LoadArgument.addInput(Address);
  Block.Ops.push_back(LoadArgument);

  // The low lane comes from the real stack argument, keeping the partial
  // register reconstruction live without making its preserved upper lanes
  // semantically observable.
  LowOp SetCH;
  SetCH.Opcode = NdOp::COPY;
  SetCH.Addr = 0x1003;
  SetCH.Output = NdVar::reg(x86reg::RCX + 1, 1);
  SetCH.addInput(NdVar::cst(5, 1));
  Block.Ops.push_back(SetCH);

  LowOp SetCL;
  SetCL.Opcode = NdOp::SUBBYTES;
  SetCL.Addr = 0x1004;
  SetCL.Output = NdVar::reg(x86reg::RCX, 1);
  SetCL.addInput(StackArgument);
  SetCL.addInput(NdVar::cst(0, TRI.PointerSize));
  Block.Ops.push_back(SetCL);

  NdVar Sum = NdVar::tmp(4, TRI.PointerSize);
  LowOp Add;
  Add.Opcode = NdOp::INT_ADD;
  Add.Addr = 0x1005;
  Add.Output = Sum;
  Add.addInput(StackArgument);
  Add.addInput(NdVar::reg(x86reg::RCX, 1));
  Block.Ops.push_back(Add);

  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1006;
  Return.addInput(Sum);
  Block.Ops.push_back(Return);

  return LowToMedConverter().convert(Low, TheArch);
}

TEST(LowToMedX86CallingConv,
     PartialLaneScratchDoesNotShiftFirstCdeclStackArgument) {
  MedFunc Med = convertX86PartialLaneStackArgument();

  ASSERT_EQ(Med.Params.size(), 1u);
  EXPECT_EQ(Med.Params[0].Kind, MedVar::Param);
  EXPECT_EQ(Med.Params[0].Id, 0);
  EXPECT_EQ(Med.Params[0].RegOff, kNoParamReg);
  EXPECT_TRUE(verifyMedFunc(Med, "test-partial-lane-cdecl-scratch"));
}

MedFunc makeX86PartialWriteScratchFlow(bool UseMaskMerge, bool ConsumeFullValue,
                                       bool CopyThroughScratch = false) {
  constexpr Arch TheArch = Arch::X86;
  MedFunc Func;
  Func.Name = "partial_write_scratch_flow";
  Func.Blocks.resize(1);
  MedBlock &Block = Func.Blocks[0];
  Block.Id = 0;

  const MedVar LiveECX = reg(1, 0, 4, x86reg::RCX, TheArch);
  addLiveIn(Block, LiveECX);

  MedVar Reconstructed;
  if (UseMaskMerge) {
    const MedVar Preserved = temp(10, 0, 4, TheArch);
    Block.Ops.push_back(binary(NdOp::INT_AND, Preserved, LiveECX,
                               MedVar::makeConst(0xFFFFFF00u, 4)));
    Reconstructed = temp(11, 0, 4, TheArch);
    Block.Ops.push_back(binary(NdOp::INT_OR, Reconstructed, Preserved,
                               MedVar::makeConst(7, 4)));
  } else {
    const MedVar OldLow = temp(12, 0, 1, TheArch);
    Block.Ops.push_back(
        binary(NdOp::SUBBYTES, OldLow, LiveECX, MedVar::makeConst(0, 4)));
    const MedVar LowWithCH = temp(13, 0, 2, TheArch);
    Block.Ops.push_back(
        binary(NdOp::CONCAT, LowWithCH, MedVar::makeConst(5, 1), OldLow));
    const MedVar OldHigh = temp(14, 0, 2, TheArch);
    Block.Ops.push_back(
        binary(NdOp::SUBBYTES, OldHigh, LiveECX, MedVar::makeConst(2, 4)));
    const MedVar WithCH = temp(15, 0, 4, TheArch);
    Block.Ops.push_back(binary(NdOp::CONCAT, WithCH, OldHigh, LowWithCH));
    const MedVar UpperThree = temp(16, 0, 3, TheArch);
    Block.Ops.push_back(
        binary(NdOp::SUBBYTES, UpperThree, WithCH, MedVar::makeConst(1, 4)));
    Reconstructed = temp(17, 0, 4, TheArch);
    Block.Ops.push_back(binary(NdOp::CONCAT, Reconstructed, UpperThree,
                               MedVar::makeConst(7, 1)));
  }

  const MedVar FullECX = reg(1, 1, 4, x86reg::RCX, TheArch);
  Block.Ops.push_back(unary(NdOp::COPY, FullECX, Reconstructed));
  MedVar Value = FullECX;
  if (CopyThroughScratch) {
    Value = reg(2, 0, 4, x86reg::RDI, TheArch);
    Block.Ops.push_back(unary(NdOp::COPY, Value, FullECX));
  }
  if (ConsumeFullValue) {
    Block.Ops.push_back(binary(NdOp::INT_ADD, temp(20, 0, 4, TheArch), Value,
                               MedVar::makeConst(1, 4)));
  } else {
    const MedVar LowLane = temp(21, 0, 1, TheArch);
    Block.Ops.push_back(
        binary(NdOp::SUBBYTES, LowLane, Value, MedVar::makeConst(0, 4)));
    Block.Ops.push_back(binary(NdOp::INT_ADD, temp(22, 0, 1, TheArch), LowLane,
                               MedVar::makeConst(1, 1)));
  }
  return Func;
}

TEST(MedCallingConvValueFlow, KeepsAConditionalMoveAfterABitScan) {
  MedFunc F;
  auto &B = F.Blocks.emplace_back();
  const auto Src = reg(1, 0, 4, x86reg::RCX, Arch::X86);
  const auto Old = reg(2, 0, 4, x86reg::RDX, Arch::X86);
  const auto Zero = temp(3, 0, 1, Arch::X86);
  const auto Count = temp(4, 0, 4, Arch::X86);
  const auto Bit = temp(5, 0, 4, Arch::X86);
  addLiveIn(B, Src);
  addLiveIn(B, Old);
  B.Ops.push_back(binary(NdOp::INT_EQUAL, Zero, Src, MedVar::makeConst(0, 4)));
  B.Ops.push_back(unary(NdOp::LZCOUNT, Count, Src));
  B.Ops.push_back(binary(NdOp::INT_SUB, Bit, MedVar::makeConst(31, 4), Count));
  auto &Choose = B.Ops.emplace_back();
  Choose.Opcode = NdOp::SELECT;
  Choose.addInput(Zero);
  Choose.addInput(Old);
  Choose.addInput(Bit);
  Choose.Output = reg(2, 1, 4, x86reg::RDX, Arch::X86);
  // bsr %ecx, %edx at offset zero preserves its own destination.
  EXPECT_TRUE(liveInOnlyFeedsScratch(F, x86reg::RDX));
  EXPECT_FALSE(liveInOnlyFeedsScratch(F, x86reg::RCX));

  // The same expression after folding a conditional move can preserve a
  // real argument. Its instruction or its destination distinguishes it.
  Choose.Addr = 3;
  EXPECT_FALSE(liveInOnlyFeedsScratch(F, x86reg::RDX));
  Choose.Output = reg(6, 1, 4, x86reg::RAX, Arch::X86);
  EXPECT_FALSE(liveInOnlyFeedsScratch(F, x86reg::RDX));
  Choose.Addr = 0;
  EXPECT_FALSE(liveInOnlyFeedsScratch(F, x86reg::RDX));
}

TEST(MedCallingConvValueFlow, DistinguishesConcatLaneScratchFromFullUse) {
  EXPECT_TRUE(liveInOnlyFeedsScratch(
      makeX86PartialWriteScratchFlow(false, false), x86reg::RCX));
  EXPECT_FALSE(liveInOnlyFeedsScratch(
      makeX86PartialWriteScratchFlow(false, true), x86reg::RCX));
}

TEST(MedCallingConvValueFlow, DistinguishesMaskMergeScratchFromFullUse) {
  EXPECT_TRUE(liveInOnlyFeedsScratch(
      makeX86PartialWriteScratchFlow(true, false), x86reg::RCX));
  EXPECT_FALSE(liveInOnlyFeedsScratch(
      makeX86PartialWriteScratchFlow(true, true), x86reg::RCX));
}

TEST(MedCallingConvValueFlow, TracksPreservedBitsThroughScratchRegisters) {
  EXPECT_TRUE(liveInOnlyFeedsScratch(
      makeX86PartialWriteScratchFlow(false, false, true), x86reg::RCX));
  EXPECT_FALSE(liveInOnlyFeedsScratch(
      makeX86PartialWriteScratchFlow(false, true, true), x86reg::RCX));
}

TEST(MedCallingConvValueFlow, ArithmeticNeedsEvidenceOfANarrowRead) {
  for (NdOp Opcode : {NdOp::INT_ADD, NdOp::INT_SUB}) {
    auto F = makeX86PartialWriteScratchFlow(true, true);
    auto &Ops = F.Blocks.front().Ops;
    Ops.back().Opcode = Opcode;
    EXPECT_FALSE(liveInOnlyFeedsScratch(F, x86reg::RCX));
    const MedVar Sum = Ops.back().Output;
    const MedVar Low = temp(31, 0, 1, Arch::X86);
    Ops.push_back(binary(NdOp::SUBBYTES, Low, Sum, MedVar::makeConst(0, 4)));
    Ops.push_back(binary(NdOp::INT_ADD, temp(32, 0, 1, Arch::X86), Low,
                         MedVar::makeConst(1, 1)));
    EXPECT_TRUE(liveInOnlyFeedsScratch(F, x86reg::RCX));
    Ops.push_back(binary(NdOp::INT_ADD, temp(33, 0, 4, Arch::X86), Sum,
                         MedVar::makeConst(1, 4)));
    EXPECT_FALSE(liveInOnlyFeedsScratch(F, x86reg::RCX));
  }
}

MedFunc convertTwoCallFPFlow(NdOp SecondOpcode, bool ReadInSuccessor,
                             bool PreserveSecondCall) {
  constexpr Arch TheArch = Arch::X64;
  constexpr va_t SecondTarget = 0x3000;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "two_call_fp_result";
  Low.Blocks.resize(ReadInSuccessor ? 2 : 1);
  Low.Blocks[0].Id = 0;
  Low.Blocks[0].StartAddr = 0x1000;
  Low.Blocks[0].EndAddr = 0x1003;
  if (ReadInSuccessor) {
    Low.Blocks[0].Succs = {1};
    Low.Blocks[1].Id = 1;
    Low.Blocks[1].StartAddr = 0x1010;
    Low.Blocks[1].EndAddr = 0x1013;
    Low.Blocks[1].Preds = {0};
  }

  LowOp FirstCall;
  FirstCall.Opcode = NdOp::CALL;
  FirstCall.Addr = 0x1000;
  FirstCall.Output = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
  FirstCall.addInput(NdVar::cst(0x2000, TRI.PointerSize));
  Low.Blocks[0].Ops.push_back(FirstCall);

  NdVar FirstResult = NdVar::tmp(100, TRI.PointerSize);
  if (!PreserveSecondCall) {
    LowOp SaveFirstResult;
    SaveFirstResult.Opcode = NdOp::COPY;
    SaveFirstResult.Addr = 0x1001;
    SaveFirstResult.Output = FirstResult;
    SaveFirstResult.addInput(NdVar::reg(TRI.IntReturnReg, TRI.PointerSize));
    Low.Blocks[0].Ops.push_back(SaveFirstResult);
  }

  LowOp SecondCall;
  SecondCall.Opcode = SecondOpcode;
  SecondCall.Addr = 0x1002;
  SecondCall.Output = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
  SecondCall.addInput(NdVar::cst(SecondTarget, TRI.PointerSize));
  Low.Blocks[0].Ops.push_back(SecondCall);

  NdVar FPBits = NdVar::tmp(101, TRI.PointerSize);
  LowOp ExtractFPBits;
  ExtractFPBits.Opcode = NdOp::SUBBYTES;
  ExtractFPBits.Addr = ReadInSuccessor ? 0x1010 : 0x1003;
  ExtractFPBits.Output = FPBits;
  ExtractFPBits.addInput(NdVar::reg(TRI.FPReturnReg, 16));
  ExtractFPBits.addInput(NdVar::cst(0, TRI.PointerSize));
  LowBlock &UseBlock = Low.Blocks[ReadInSuccessor ? 1 : 0];
  UseBlock.Ops.push_back(ExtractFPBits);

  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  if (PreserveSecondCall) {
    Return.addInput(FPBits);
  } else {
    NdVar Combined = NdVar::tmp(102, TRI.PointerSize);
    LowOp Combine;
    Combine.Opcode = NdOp::INT_ADD;
    Combine.Addr = ReadInSuccessor ? 0x1011 : 0x1004;
    Combine.Output = Combined;
    Combine.addInput(FirstResult);
    Combine.addInput(FPBits);
    UseBlock.Ops.push_back(Combine);
    Return.addInput(Combined);
  }
  Return.Addr = ReadInSuccessor ? 0x1012 : 0x1005;
  UseBlock.Ops.push_back(Return);

  const std::set<va_t> PreservingTargets =
      PreserveSecondCall ? std::set<va_t>{SecondTarget} : std::set<va_t>{};
  LowToMedConverter Converter;
  Converter.setStackProbeSlots(&PreservingTargets);
  return Converter.convert(Low, TheArch);
}

std::vector<const MedOp *> callOps(const MedFunc &Med) {
  std::vector<const MedOp *> Calls;
  for (const MedBlock &Block : Med.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        Calls.push_back(&Op);
  return Calls;
}

TEST(LowToMedCallReturnFP, LaterCallOwnsTheSubsequentFPResult) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  MedFunc Med = convertTwoCallFPFlow(NdOp::CALL, false, false);
  std::vector<const MedOp *> Calls = callOps(Med);

  ASSERT_EQ(Calls.size(), 2u);
  EXPECT_EQ(Calls[0]->Output.Kind, MedVar::Reg);
  EXPECT_EQ(Calls[0]->Output.RegOff, TRI.IntReturnReg);
  EXPECT_EQ(Calls[1]->Output.Kind, MedVar::Reg);
  EXPECT_EQ(Calls[1]->Output.RegOff, TRI.FPReturnReg);
  EXPECT_TRUE(verifyMedFunc(Med, "test-two-call-fp-result"));
}

TEST(LowToMedCallReturnFP,
     LaterIndirectCallOwnsFPResultReadInDominatedSuccessor) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  MedFunc Med = convertTwoCallFPFlow(NdOp::INDIR_CALL, true, false);
  std::vector<const MedOp *> Calls = callOps(Med);

  ASSERT_EQ(Calls.size(), 2u);
  EXPECT_EQ(Calls[0]->Output.Kind, MedVar::Reg);
  EXPECT_EQ(Calls[0]->Output.RegOff, TRI.IntReturnReg);
  EXPECT_EQ(Calls[1]->Output.Kind, MedVar::Reg);
  EXPECT_EQ(Calls[1]->Output.RegOff, TRI.FPReturnReg);
  EXPECT_TRUE(verifyMedFunc(Med, "test-cross-block-two-call-fp-result"));
}

TEST(LowToMedCallReturnFP, CallerSavedPreservingCallKeepsPriorFPResult) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  MedFunc Med = convertTwoCallFPFlow(NdOp::CALL, false, true);
  std::vector<const MedOp *> Calls = callOps(Med);

  ASSERT_EQ(Calls.size(), 2u);
  EXPECT_EQ(Calls[0]->Output.Kind, MedVar::Reg);
  EXPECT_EQ(Calls[0]->Output.RegOff, TRI.FPReturnReg);
  EXPECT_TRUE(Calls[1]->PreservesCallerSaved);
  EXPECT_EQ(Calls[1]->Output.Size, 0u);
  EXPECT_FALSE(std::any_of(Med.CallClobbers.begin(), Med.CallClobbers.end(),
                           [&](const MedCallClobber &Clobber) {
                             return Clobber.CallSiteId ==
                                        Calls[1]->CallSiteId &&
                                    Clobber.Value.Kind == MedVar::Reg &&
                                    Clobber.Value.RegOff == TRI.FPReturnReg;
                           }));
  EXPECT_TRUE(verifyMedFunc(Med, "test-preserved-fp-result"));
}

TEST(LowToMedSSA, ModelsItaniumLandingPadRegistersAsExceptionalLiveIns) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "itanium_landing_pad_live_ins";
  Low.ExceptionMetadata.emplace();
  Low.ExceptionMetadata->Itanium.emplace();
  Low.ExceptionMetadata->Itanium->IsCallSiteAddressForm = true;
  Low.Blocks.resize(3);
  ASSERT_GT(TRI.IntReturnRegs.size(), 1u);

  Low.Blocks[0].Id = 0;
  Low.Blocks[0].StartAddr = 0x1000;
  Low.Blocks[0].EndAddr = 0x1001;
  ExceptionalEdge ToHandler;
  ToHandler.BlockId = 2;
  ToHandler.TargetVA = 0x1100;
  ToHandler.Kind = ExceptionalEdgeKind::ItaniumCatchPad;
  Low.Blocks[0].ExceptionalSuccs.push_back(ToHandler);
  LowOp SetFrame;
  SetFrame.Opcode = NdOp::INT_ADD;
  SetFrame.Addr = 0x1000;
  SetFrame.Output = NdVar::reg(TRI.FramePointer, TRI.PointerSize);
  SetFrame.addInput(NdVar::reg(TRI.StackPointer, TRI.PointerSize));
  SetFrame.addInput(NdVar::cst(16, TRI.PointerSize));
  Low.Blocks[0].Ops.push_back(SetFrame);
  LowOp NormalReturn;
  NormalReturn.Opcode = NdOp::RETURN;
  NormalReturn.Addr = 0x1000;
  Low.Blocks[0].Ops.push_back(NormalReturn);

  Low.Blocks[1].Id = 1;
  Low.Blocks[1].StartAddr = 0x1080;
  Low.Blocks[1].EndAddr = 0x1080;

  Low.Blocks[2].Id = 2;
  Low.Blocks[2].StartAddr = 0x1100;
  Low.Blocks[2].EndAddr = 0x1103;
  ExceptionalEdge FromCall;
  FromCall.BlockId = 0;
  FromCall.TargetVA = 0x1100;
  FromCall.Kind = ExceptionalEdgeKind::ItaniumCatchPad;
  Low.Blocks[2].ExceptionalPreds.push_back(FromCall);
  NdVar NarrowException = NdVar::tmp(0x7FF0, 4);
  LowOp ReadNarrowException;
  ReadNarrowException.Opcode = NdOp::COPY;
  ReadNarrowException.Addr = 0x1100;
  ReadNarrowException.Output = NarrowException;
  ReadNarrowException.addInput(NdVar::reg(TRI.IntReturnReg, 4));
  Low.Blocks[2].Ops.push_back(ReadNarrowException);
  NdVar Pair = NdVar::tmp(0x8000, TRI.PointerSize);
  LowOp Combine;
  Combine.Opcode = NdOp::INT_ADD;
  Combine.Addr = 0x1100;
  Combine.Output = Pair;
  Combine.addInput(NdVar::reg(TRI.IntReturnReg, TRI.PointerSize));
  Combine.addInput(NdVar::reg(TRI.IntReturnRegs[1], TRI.PointerSize));
  Low.Blocks[2].Ops.push_back(Combine);
  NdVar WithFrame = NdVar::tmp(0x8010, TRI.PointerSize);
  LowOp UseFrame;
  UseFrame.Opcode = NdOp::INT_ADD;
  UseFrame.Addr = 0x1101;
  UseFrame.Output = WithFrame;
  UseFrame.addInput(Pair);
  UseFrame.addInput(NdVar::reg(TRI.FramePointer, TRI.PointerSize));
  Low.Blocks[2].Ops.push_back(UseFrame);
  LowOp HandlerReturn;
  HandlerReturn.Opcode = NdOp::RETURN;
  HandlerReturn.Addr = 0x1102;
  HandlerReturn.addInput(WithFrame);
  Low.Blocks[2].Ops.push_back(HandlerReturn);

  MedFunc Med = LowToMedConverter().convert(Low, TheArch);
  ASSERT_EQ(Med.Blocks.size(), 2u);
  ASSERT_EQ(Med.Blocks[0].ExceptionalSuccs.size(), 1u);
  EXPECT_EQ(Med.Blocks[0].ExceptionalSuccs[0].BlockId, 1);
  ASSERT_EQ(Med.Blocks[1].ExceptionalPreds.size(), 1u);
  EXPECT_EQ(Med.Blocks[1].ExceptionalPreds[0].BlockId, 0);
  bool SawException = false;
  bool SawSelector = false;
  bool SawWideSelector = false;
  bool SawFlowingFramePointer = false;
  bool SawHandlerFrameLiveIn = false;
  for (const MedBlock &Block : Med.Blocks) {
    for (const MedOp &Op : Block.Ops) {
      SawHandlerFrameLiveIn |= Block.Id == 1 && Op.Opcode == NdOp::COPY &&
                               Op.Output.Kind == MedVar::Reg &&
                               Op.Output.RegOff == TRI.FramePointer &&
                               Op.NumInputs == 1 &&
                               Op.Inputs[0].Kind == MedVar::Reg &&
                               Op.Inputs[0].RegOff == TRI.FramePointer;
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        if (Op.Inputs[I].Kind == MedVar::EHException) {
          SawException = true;
          EXPECT_EQ(Op.Inputs[I].Size, TRI.PointerSize);
        }
        if (Op.Inputs[I].Kind == MedVar::EHSelector) {
          SawSelector = true;
          EXPECT_EQ(Op.Inputs[I].Size, 4u);
          // The personality routine sets all of X1 from the int selector
          // (`_Unwind_SetGR`), so the handler's read of X1 is the selector
          // sign-extended, not a 4-byte value with an unknown upper half.
          if (Op.Output.Size > 4) {
            SawWideSelector = true;
            EXPECT_EQ(Op.Opcode, NdOp::INT_SEXT);
          }
        }
        SawFlowingFramePointer |= Block.Id == 1 &&
                                  Op.Inputs[I].Kind == MedVar::Reg &&
                                  Op.Inputs[I].RegOff == TRI.FramePointer;
      }
    }
  }
  EXPECT_TRUE(SawException);
  EXPECT_TRUE(SawSelector);
  EXPECT_TRUE(SawWideSelector);
  EXPECT_TRUE(SawFlowingFramePointer);
  EXPECT_FALSE(SawHandlerFrameLiveIn);
  EXPECT_TRUE(verifyMedFunc(Med, "test-itanium-landing-pad-live-ins"));
}

/// A function whose call at 0x1000 unwinds into the landing pad at 0x1100,
/// and so ends its block, with \p After as the code of the block it goes on
/// in at 0x1004 (CFGBuilder::unwindsIntoCurrentLandingPadBefore).
LowFunc invokeThenBlock(Arch TheArch, LowOp Call, std::vector<LowOp> After) {
  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "invoke_then_block";
  Low.ExceptionMetadata.emplace();
  Low.ExceptionMetadata->Itanium.emplace();
  Low.ExceptionMetadata->Itanium->IsCallSiteAddressForm = true;
  Low.Blocks.resize(3);
  for (int I = 0; I < 3; ++I)
    Low.Blocks[I].Id = I;
  Low.Blocks[0].StartAddr = 0x1000;
  Low.Blocks[0].EndAddr = 0x1004;
  Call.Addr = 0x1000;
  Low.Blocks[0].Ops.push_back(std::move(Call));
  Low.Blocks[0].Succs = {1};
  Low.Blocks[1].Preds = {0};
  ExceptionalEdge ToPad;
  ToPad.BlockId = 2;
  ToPad.TargetVA = 0x1100;
  ToPad.Kind = ExceptionalEdgeKind::ItaniumCleanupPad;
  Low.Blocks[0].ExceptionalSuccs.push_back(ToPad);
  ExceptionalEdge FromCall = ToPad;
  FromCall.BlockId = 0;
  Low.Blocks[2].ExceptionalPreds.push_back(FromCall);
  Low.Blocks[1].StartAddr = 0x1004;
  Low.Blocks[1].EndAddr = 0x1010;
  Low.Blocks[1].Ops = std::move(After);
  Low.Blocks[2].StartAddr = 0x1100;
  Low.Blocks[2].EndAddr = 0x1104;
  LowOp PadReturn;
  PadReturn.Opcode = NdOp::RETURN;
  PadReturn.Addr = 0x1100;
  Low.Blocks[2].Ops.push_back(PadReturn);
  (void)TheArch;
  return Low;
}

/// A store at \p At of register \p RegOff to the stack pointer plus \p Offset.
std::vector<LowOp> storeAt(const TargetRegInfo &TRI, va_t At, uint64_t RegOff,
                           uint16_t Size, int64_t Offset, int TempId) {
  LowOp Address;
  Address.Opcode = NdOp::INT_ADD;
  Address.Addr = At;
  Address.Output = NdVar::tmp(TempId, TRI.PointerSize);
  Address.addInput(NdVar::reg(TRI.StackPointer, TRI.PointerSize));
  Address.addInput(NdVar::cst(Offset, TRI.PointerSize));
  LowOp Store;
  Store.Opcode = NdOp::STORE;
  Store.Addr = At;
  Store.addInput(NdVar::tmp(TempId, TRI.PointerSize));
  Store.addInput(NdVar::reg(RegOff, Size));
  return {Address, Store};
}

/// The operation of \p Block that stores register \p RegOff.
const MedOp *storeOf(const MedBlock &Block, uint64_t RegOff) {
  for (const MedOp &Op : Block.Ops)
    if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
        Op.Inputs[1].Kind == MedVar::Reg && Op.Inputs[1].RegOff == RegOff)
      return &Op;
  return nullptr;
}

/// The extract of register \p RegOff from \p Result, the output of a call
/// whose results were split into registers.
const MedOp *extractOf(const MedFunc &Func, const MedVar &Result,
                       uint64_t RegOff) {
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs >= 1 &&
          Op.Inputs[0].Kind == Result.Kind && Op.Inputs[0].Id == Result.Id &&
          Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == RegOff)
        return &Op;
  return nullptr;
}

TEST(LowToMedSSA, AnInvokesResultPairIsReadWhereItsCodeGoesOn) {
  // An indirect call takes no pair from a callee body: only the reads of its
  // straight-line code after it show the pair, here in the next block.
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  ASSERT_EQ(TRI.IntReturnRegs.size(), 2u);
  LowOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.Output = NdVar::reg(TRI.IntReturnReg, 8);
  Call.addInput(NdVar::reg(a64reg::X8, 8));
  std::vector<LowOp> After =
      storeAt(TRI, 0x1004, TRI.IntReturnReg, 8, 0, 0x7000);
  for (LowOp &Op : storeAt(TRI, 0x1004, TRI.IntReturnRegs[1], 8, 8, 0x7010))
    After.push_back(std::move(Op));
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1008;
  After.push_back(Return);

  MedFunc Med = LowToMedConverter().convert(
      invokeThenBlock(TheArch, std::move(Call), std::move(After)), TheArch);
  ASSERT_EQ(Med.Blocks.size(), 3u);
  const MedOp *Invoke = nullptr;
  for (const MedOp &Op : Med.Blocks[0].Ops)
    if (Op.Opcode == NdOp::INDIR_CALL)
      Invoke = &Op;
  ASSERT_NE(Invoke, nullptr);
  ASSERT_TRUE(Invoke->RegisterReturnFields);
  ASSERT_EQ(Invoke->RegisterReturnFields->size(), 2u);
  EXPECT_EQ((*Invoke->RegisterReturnFields)[1].RegOff, TRI.IntReturnRegs[1]);
  const MedOp *Second = extractOf(Med, Invoke->Output, TRI.IntReturnRegs[1]);
  const MedOp *Store = storeOf(Med.Blocks[1], TRI.IntReturnRegs[1]);
  ASSERT_NE(Second, nullptr);
  ASSERT_NE(Store, nullptr);
  EXPECT_EQ(Store->Inputs[1].Id, Second->Output.Id);
  EXPECT_EQ(Store->Inputs[1].SSAVer, Second->Output.SSAVer);
  EXPECT_TRUE(verifyMedFunc(Med, "test-invoke-result-pair"));
}

TEST(LowToMedSSA, AnInvokesWideResultIsReadWhereItsCodeGoesOn) {
  constexpr Arch TheArch = Arch::ARM;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  ASSERT_GE(TRI.IntReturnRegs.size(), 2u);
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = NdVar::reg(TRI.IntReturnReg, 4);
  Call.addInput(NdVar::cst(0x2000, 4));
  std::vector<LowOp> After =
      storeAt(TRI, 0x1004, TRI.IntReturnReg, 4, 0, 0x7000);
  for (LowOp &Op : storeAt(TRI, 0x1008, TRI.IntReturnRegs[1], 4, 4, 0x7010))
    After.push_back(std::move(Op));
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x100C;
  After.push_back(Return);

  MedFunc Med = LowToMedConverter().convert(
      invokeThenBlock(TheArch, std::move(Call), std::move(After)), TheArch);
  ASSERT_EQ(Med.Blocks.size(), 3u);
  const MedOp *Invoke = nullptr;
  for (const MedOp &Op : Med.Blocks[0].Ops)
    if (Op.Opcode == NdOp::CALL)
      Invoke = &Op;
  ASSERT_NE(Invoke, nullptr);
  EXPECT_EQ(Invoke->Output.Kind, MedVar::Temp);
  EXPECT_EQ(Invoke->Output.Size, 8u);
  const MedOp *High = extractOf(Med, Invoke->Output, TRI.IntReturnRegs[1]);
  const MedOp *Store = storeOf(Med.Blocks[1], TRI.IntReturnRegs[1]);
  ASSERT_NE(High, nullptr);
  ASSERT_NE(Store, nullptr);
  EXPECT_EQ(Store->Inputs[1].Id, High->Output.Id);
  EXPECT_EQ(Store->Inputs[1].SSAVer, High->Output.SSAVer);
  EXPECT_TRUE(verifyMedFunc(Med, "test-invoke-wide-result"));
}

TEST(MedVerifier, RejectsCallClobberExplicitDefinitionCollision) {
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedVar Clobber = reg(2, 1, 8, TRI.IntParamRegs[1], TheArch);

  MedFunc Func;
  Func.Blocks.resize(1);
  Func.Blocks[0].Id = 0;
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.CallSiteId = 1;
  Call.Output = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Call.addInput(MedVar::makeConst(0x1000, TRI.PointerSize));
  Func.Blocks[0].Ops.push_back(Call);
  Func.Blocks[0].Ops.push_back(
      unary(NdOp::COPY, Clobber, MedVar::makeConst(0, 8)));
  Func.CallClobbers.push_back({Clobber, 1});

  EXPECT_FALSE(verifyMedFunc(Func, "test-call-clobber-collision"));
}

MedFunc predicatedControlFunction(llvm::StringRef Name, NdOp EffectOpcode,
                                  va_t EntryAddress = 0x1000) {
  const va_t ContinueAddress = EntryAddress + 4;
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::ARM);

  MedFunc Func;
  Func.Entry = EntryAddress;
  Func.Name = Name.str();
  Func.CC = CallingConv::ARM_AAPCS;
  Func.ReturnType = NdType::makeVoid();

  MedVar GuardValue = reg(1, 0, 1, TRI.IntParamRegs[0], Arch::ARM);
  Func.Params.push_back(GuardValue);
  MedVar IndirectTarget;
  if (EffectOpcode == NdOp::INDIR_CALL || EffectOpcode == NdOp::INDIR_BR) {
    IndirectTarget = reg(2, 0, TRI.PointerSize, TRI.IntParamRegs[1], Arch::ARM);
    Func.Params.push_back(IndirectTarget);
  }
  MedVar MemoryAddress;
  MedVar StoredValue;
  if (EffectOpcode == NdOp::LOAD || EffectOpcode == NdOp::STORE) {
    MemoryAddress = reg(2, 0, TRI.PointerSize, TRI.IntParamRegs[1], Arch::ARM);
    Func.Params.push_back(MemoryAddress);
    if (EffectOpcode == NdOp::STORE) {
      StoredValue = reg(3, 0, 4, TRI.IntParamRegs[2], Arch::ARM);
      Func.Params.push_back(StoredValue);
    }
  }

  MedBlock Guarded;
  Guarded.Id = 0;
  Guarded.StartAddr = EntryAddress;
  Guarded.EndAddr = ContinueAddress;
  Guarded.Succs = {1};

  MedOp Guard;
  Guard.Opcode = NdOp::COND_BR;
  Guard.Addr = EntryAddress;
  Guard.addInput(MedVar::makeConst(ContinueAddress, TRI.PointerSize));
  Guard.addInput(GuardValue);
  Guarded.Ops.push_back(Guard);

  MedOp Effect;
  Effect.Opcode = EffectOpcode;
  Effect.Addr = EntryAddress;
  if (EffectOpcode == NdOp::CALL)
    Effect.addInput(MedVar::makeConst(0x2000, TRI.PointerSize));
  else if (EffectOpcode == NdOp::INDIR_CALL || EffectOpcode == NdOp::INDIR_BR)
    Effect.addInput(IndirectTarget);
  else if (EffectOpcode == NdOp::LOAD) {
    Effect.Output = temp(4, 0, 4, Arch::ARM);
    Effect.addInput(MemoryAddress);
  } else if (EffectOpcode == NdOp::STORE) {
    Effect.addInput(MemoryAddress);
    Effect.addInput(StoredValue);
  }
  Guarded.Ops.push_back(Effect);

  MedBlock Continued;
  Continued.Id = 1;
  Continued.StartAddr = ContinueAddress;
  Continued.EndAddr = ContinueAddress + 4;
  Continued.Preds = {0};
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = ContinueAddress;
  Continued.Ops.push_back(Return);

  Func.Blocks.push_back(std::move(Guarded));
  Func.Blocks.push_back(std::move(Continued));
  return Func;
}

llvm::Function *verifiedFunction(llvm::Module &Module, llvm::StringRef Name) {
  std::string Verification;
  llvm::raw_string_ostream VerificationOS(Verification);
  EXPECT_FALSE(llvm::verifyModule(Module, &VerificationOS)) << Verification;
  llvm::Function *Function = Module.getFunction(Name);
  EXPECT_NE(Function, nullptr);
  return Function;
}

TEST(MedLLVMReturn, UsesLatestAliasedDefinitionBeforeCoercion) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x5000;
  Func.Name = "latest_return_alias";
  Func.ReturnType = NdType::makeInt(8, false);
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.EndAddr = Func.Entry + 12;

  MedOp Older;
  Older.Opcode = NdOp::COPY;
  Older.Output = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Older.addInput(MedVar::makeConst(0x1122334455667788ULL, 8));
  Block.Ops.push_back(Older);

  MedOp Newer;
  Newer.Opcode = NdOp::COPY;
  Newer.Output = reg(2, 1, 4, TRI.IntReturnReg, TheArch);
  Newer.addInput(MedVar::makeConst(0x55667788, 4));
  Block.Ops.push_back(Newer);

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Func.Entry + 8;
  Block.Ops.push_back(Return);
  Func.Blocks.push_back(std::move(Block));

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, TheArch);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  const llvm::ReturnInst *ReturnInst = nullptr;
  bool HasZExt = false;
  for (const llvm::BasicBlock &BB : *Function)
    for (const llvm::Instruction &Instruction : BB) {
      if (auto *Candidate = llvm::dyn_cast<llvm::ReturnInst>(&Instruction))
        ReturnInst = Candidate;
      HasZExt |= llvm::isa<llvm::ZExtInst>(&Instruction);
    }
  ASSERT_NE(ReturnInst, nullptr);
  EXPECT_TRUE(HasZExt);
}

TEST(MedLLVMReturn, UsesWidestAuthoritativeIntegerReturnPhi) {
  constexpr Arch TheArch = Arch::X64;
  constexpr va_t EntryAddress = 0x5080;
  constexpr va_t LeftAddress = EntryAddress + 0x10;
  constexpr va_t RightAddress = EntryAddress + 0x20;
  constexpr va_t ReturnAddress = EntryAddress + 0x30;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = EntryAddress;
  Func.Name = "widest_integer_return_phi";
  Func.ReturnType = NdType::makeInt(8, false);
  MedVar Condition = reg(1, 0, 8, x86reg::RDI, TheArch);
  Func.Params.push_back(Condition);

  MedBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = EntryAddress;
  Entry.EndAddr = EntryAddress + 1;
  Entry.Succs = {1, 2};
  MedOp Split;
  Split.Opcode = NdOp::COND_BR;
  Split.addInput(MedVar::makeConst(LeftAddress, 8));
  Split.addInput(Condition);
  Entry.Ops.push_back(std::move(Split));

  auto makePredecessor = [&](int Id, va_t Address) {
    MedBlock Block;
    Block.Id = Id;
    Block.StartAddr = Address;
    Block.EndAddr = Address + 1;
    Block.Preds = {0};
    Block.Succs = {3};
    MedOp Branch;
    Branch.Opcode = NdOp::BRANCH;
    Branch.addInput(MedVar::makeConst(ReturnAddress, 8));
    Block.Ops.push_back(std::move(Branch));
    return Block;
  };

  MedBlock ReturnBlock;
  ReturnBlock.Id = 3;
  ReturnBlock.StartAddr = ReturnAddress;
  ReturnBlock.EndAddr = ReturnAddress + 1;
  ReturnBlock.Preds = {1, 2};

  PhiNode Narrow;
  Narrow.Output = reg(2, 1, 4, TRI.IntReturnReg, TheArch);
  Narrow.Args = {{1, MedVar::makeConst(3, 4)}, {2, MedVar::makeConst(4, 4)}};
  ReturnBlock.Phis.push_back(std::move(Narrow));

  PhiNode Wide;
  Wide.Output = reg(3, 1, 8, TRI.IntReturnReg, TheArch);
  Wide.Args = {{1, MedVar::makeConst(UINT64_C(0x100000003), 8)},
               {2, MedVar::makeConst(UINT64_C(0x200000004), 8)}};
  ReturnBlock.Phis.push_back(std::move(Wide));

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = ReturnAddress;
  ReturnBlock.Ops.push_back(Return);

  Func.Blocks = {std::move(Entry), makePredecessor(1, LeftAddress),
                 makePredecessor(2, RightAddress), std::move(ReturnBlock)};

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, TheArch);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  const llvm::ReturnInst *ReturnInst = nullptr;
  for (const llvm::BasicBlock &BB : *Function)
    for (const llvm::Instruction &Instruction : BB)
      if (auto *Candidate = llvm::dyn_cast<llvm::ReturnInst>(&Instruction))
        ReturnInst = Candidate;
  ASSERT_NE(ReturnInst, nullptr);
  ASSERT_NE(ReturnInst->getReturnValue(), nullptr);
  EXPECT_FALSE(llvm::isa<llvm::ZExtInst>(ReturnInst->getReturnValue()))
      << "a preceding EAX phi must not hide the loop-carried RAX value";
}

TEST(MedLLVMCall, ARecordResultsBytesComeFromItsFieldsNotAWideInteger) {
  // modelCallStructReturn packs the three registers a call returns into one
  // 20-byte temporary. A read of eight bytes at offset 8 spans the 4-byte
  // second field and half the third. It takes them from the returned
  // aggregate: no integer wider than 128 bits, which C has on no AArch64
  // compiler, feeds it.
  constexpr Arch TheArch = Arch::AArch64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "record_result_bytes";
  Func.ReturnType = NdType::makeInt(8, false);
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.EndAddr = Func.Entry + 8;
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = Func.Entry;
  Call.CallSiteId = 1;
  Call.Output = temp(100, 0, 20, TheArch);
  Call.addInput(MedVar::makeConst(0x2000, TRI.PointerSize));
  auto Fields = std::make_shared<std::vector<MedReturnReg>>();
  Fields->push_back({TRI.IntReturnRegs[0], 8, false});
  Fields->push_back({TRI.IntReturnRegs[1], 4, false});
  Fields->push_back({TRI.IntParamRegs[2], 8, false});
  Call.RegisterReturnFields = Fields;
  Block.Ops.push_back(Call);
  MedOp Spanning;
  Spanning.Opcode = NdOp::SUBBYTES;
  Spanning.Addr = Func.Entry;
  Spanning.Output = reg(1, 1, 8, TRI.IntReturnReg, TheArch);
  Spanning.addInput(Call.Output);
  Spanning.addInput(MedVar::makeConst(8, TRI.PointerSize));
  Block.Ops.push_back(Spanning);
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Func.Entry + 4;
  Return.addInput(Spanning.Output);
  Block.Ops.push_back(Return);
  Func.Blocks = {std::move(Block)};

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, TheArch);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);
  const llvm::ReturnInst *ReturnInst = nullptr;
  for (const llvm::BasicBlock &BB : *Function)
    for (const llvm::Instruction &Instruction : BB)
      if (auto *Candidate = llvm::dyn_cast<llvm::ReturnInst>(&Instruction))
        ReturnInst = Candidate;
  ASSERT_NE(ReturnInst, nullptr);
  // Everything the returned value is computed from, through memory the
  // emitter's slots hold too.
  std::vector<const llvm::Value *> Work{ReturnInst->getReturnValue()};
  std::set<const llvm::Value *> Seen;
  unsigned Widest = 0;
  bool ReadsAggregate = false;
  while (!Work.empty()) {
    const llvm::Value *Value = Work.back();
    Work.pop_back();
    if (!Value || !Seen.insert(Value).second)
      continue;
    if (Value->getType()->isIntegerTy())
      Widest = std::max(Widest, Value->getType()->getIntegerBitWidth());
    ReadsAggregate |= llvm::isa<llvm::ExtractValueInst>(Value);
    if (const auto *User = llvm::dyn_cast<llvm::User>(Value))
      for (const llvm::Value *Operand : User->operands())
        Work.push_back(Operand);
    if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Value))
      for (const llvm::User *Writer : Load->getPointerOperand()->users())
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(Writer))
          Work.push_back(Store->getValueOperand());
  }
  EXPECT_TRUE(ReadsAggregate);
  EXPECT_LE(Widest, 128u);
}

TEST(MedLLVMReturn, UsesWidestIntegerReturnPhiOfAnEpiloguePredecessor) {
  // A libzstd routine returns -1 after `mov rax, -1` on one path, a
  // callee's error on another and 0 after `xor eax, eax` on a third, through
  // a stack-check block to a shared epilogue. The return block has no phi,
  // so the walk reads its predecessor's: there the EAX phi, which keeps
  // EAX's older value on the RAX paths, comes before the RAX phi.
  constexpr Arch TheArch = Arch::X64;
  constexpr va_t EntryAddress = 0x5180;
  constexpr va_t LeftAddress = EntryAddress + 0x10;
  constexpr va_t RightAddress = EntryAddress + 0x20;
  constexpr va_t JoinAddress = EntryAddress + 0x30;
  constexpr va_t ReturnAddress = EntryAddress + 0x40;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = EntryAddress;
  Func.Name = "widest_return_phi_before_epilogue";
  Func.ReturnType = NdType::makeInt(8, false);
  MedVar Condition = reg(1, 0, 8, x86reg::RDI, TheArch);
  Func.Params.push_back(Condition);

  MedBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = EntryAddress;
  Entry.EndAddr = EntryAddress + 1;
  Entry.Succs = {1, 2};
  MedOp Split;
  Split.Opcode = NdOp::COND_BR;
  Split.addInput(MedVar::makeConst(LeftAddress, 8));
  Split.addInput(Condition);
  Entry.Ops.push_back(std::move(Split));

  auto makePredecessor = [&](int Id, va_t Address) {
    MedBlock Block;
    Block.Id = Id;
    Block.StartAddr = Address;
    Block.EndAddr = Address + 1;
    Block.Preds = {0};
    Block.Succs = {3};
    MedOp Branch;
    Branch.Opcode = NdOp::BRANCH;
    Branch.addInput(MedVar::makeConst(JoinAddress, 8));
    Block.Ops.push_back(std::move(Branch));
    return Block;
  };

  MedBlock Join;
  Join.Id = 3;
  Join.StartAddr = JoinAddress;
  Join.EndAddr = JoinAddress + 1;
  Join.Preds = {1, 2};
  Join.Succs = {4};
  PhiNode Narrow;
  Narrow.Output = reg(2, 1, 4, TRI.IntReturnReg, TheArch);
  Narrow.Args = {{1, MedVar::makeConst(2, 4)}, {2, MedVar::makeConst(0, 4)}};
  Join.Phis.push_back(std::move(Narrow));
  PhiNode Wide;
  Wide.Output = reg(3, 1, 8, TRI.IntReturnReg, TheArch);
  Wide.Args = {{1, MedVar::makeConst(UINT64_C(0xFFFFFFFFFFFFFFFF), 8)},
               {2, MedVar::makeConst(0, 8)}};
  Join.Phis.push_back(std::move(Wide));
  MedOp ToEpilogue;
  ToEpilogue.Opcode = NdOp::BRANCH;
  ToEpilogue.addInput(MedVar::makeConst(ReturnAddress, 8));
  Join.Ops.push_back(std::move(ToEpilogue));

  MedBlock Epilogue;
  Epilogue.Id = 4;
  Epilogue.StartAddr = ReturnAddress;
  Epilogue.EndAddr = ReturnAddress + 1;
  Epilogue.Preds = {3};
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = ReturnAddress;
  Return.addInput(reg(3, 1, 8, TRI.IntReturnReg, TheArch));
  Epilogue.Ops.push_back(Return);

  Func.Blocks = {std::move(Entry), makePredecessor(1, LeftAddress),
                 makePredecessor(2, RightAddress), std::move(Join),
                 std::move(Epilogue)};

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, TheArch);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);
  llvm::DominatorTree Dominators(*Function);
  std::vector<llvm::AllocaInst *> Slots;
  for (llvm::Instruction &Instruction : Function->getEntryBlock())
    if (auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(&Instruction);
        Slot && llvm::isAllocaPromotable(Slot))
      Slots.push_back(Slot);
  llvm::PromoteMemToReg(Slots, Dominators);

  const llvm::ReturnInst *ReturnInst = nullptr;
  for (const llvm::BasicBlock &BB : *Function)
    for (const llvm::Instruction &Instruction : BB)
      if (auto *Candidate = llvm::dyn_cast<llvm::ReturnInst>(&Instruction))
        ReturnInst = Candidate;
  ASSERT_NE(ReturnInst, nullptr);
  const auto *Merged =
      llvm::dyn_cast_or_null<llvm::PHINode>(ReturnInst->getReturnValue());
  ASSERT_NE(Merged, nullptr) << "the return reads a merge of both paths";
  bool SawError = false;
  for (const llvm::Value *Incoming : Merged->incoming_values())
    if (const auto *Constant = llvm::dyn_cast<llvm::ConstantInt>(Incoming))
      SawError |= Constant->getZExtValue() == UINT64_C(0xFFFFFFFFFFFFFFFF);
  EXPECT_TRUE(SawError) << "the RAX path returns the whole 64-bit -1";
}

TEST(MedLLVMReturn, UsesLatestFloatDefinitionBeforeWidthPreference) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x5100;
  Func.Name = "latest_float_return_alias";
  Func.ReturnType = NdType::makeFloat(4);
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.EndAddr = Func.Entry + 12;

  MedOp Older;
  Older.Opcode = NdOp::COPY;
  Older.Output = reg(1, 1, 16, TRI.fpReturnModelReg(), TheArch);
  Older.addInput(MedVar::makeConst(0x1122334455667788ULL, 16));
  Block.Ops.push_back(Older);

  MedOp Newer;
  Newer.Opcode = NdOp::COPY;
  Newer.Output = reg(2, 1, 4, TRI.fpReturnModelReg(), TheArch);
  Newer.addInput(MedVar::makeConst(0x3f800000ULL, 4));
  Block.Ops.push_back(Newer);

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Func.Entry + 8;
  Block.Ops.push_back(Return);
  Func.Blocks.push_back(std::move(Block));

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, TheArch);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  const llvm::ReturnInst *ReturnInst = nullptr;
  for (const llvm::BasicBlock &BB : *Function)
    for (const llvm::Instruction &Instruction : BB)
      if (auto *Candidate = llvm::dyn_cast<llvm::ReturnInst>(&Instruction))
        ReturnInst = Candidate;
  ASSERT_NE(ReturnInst, nullptr);

  auto *ReturnBitCast =
      llvm::dyn_cast<llvm::BitCastInst>(ReturnInst->getReturnValue());
  ASSERT_NE(ReturnBitCast, nullptr);
  auto *Widened = llvm::dyn_cast<llvm::ZExtInst>(ReturnBitCast->getOperand(0));
  ASSERT_NE(Widened, nullptr);
  EXPECT_EQ(Widened->getSrcTy()->getIntegerBitWidth(), 32u);
}

TEST(MedLLVMReturn, UsesLatestFloatPredecessorDefinitionBeforeWidthPreference) {
  constexpr Arch TheArch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);

  MedFunc Func;
  Func.Entry = 0x5200;
  Func.Name = "latest_float_predecessor_return_alias";
  Func.ReturnType = NdType::makeFloat(4);

  MedBlock Producer;
  Producer.Id = 0;
  Producer.StartAddr = Func.Entry;
  Producer.EndAddr = Func.Entry + 8;
  Producer.Succs = {1};
  MedOp Older;
  Older.Opcode = NdOp::COPY;
  Older.Output = reg(1, 1, 16, TRI.fpReturnModelReg(), TheArch);
  Older.addInput(MedVar::makeConst(0x1122334455667788ULL, 16));
  Producer.Ops.push_back(Older);
  MedOp Newer;
  Newer.Opcode = NdOp::COPY;
  Newer.Output = reg(2, 1, 4, TRI.fpReturnModelReg(), TheArch);
  Newer.addInput(MedVar::makeConst(0x3f800000ULL, 4));
  Producer.Ops.push_back(Newer);

  MedBlock ReturnBlock;
  ReturnBlock.Id = 1;
  ReturnBlock.StartAddr = Func.Entry + 8;
  ReturnBlock.EndAddr = Func.Entry + 12;
  ReturnBlock.Preds = {0};
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Func.Entry + 8;
  ReturnBlock.Ops.push_back(Return);
  Func.Blocks = {std::move(Producer), std::move(ReturnBlock)};

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, TheArch);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  const llvm::ReturnInst *ReturnInst = nullptr;
  for (const llvm::BasicBlock &BB : *Function)
    for (const llvm::Instruction &Instruction : BB)
      if (auto *Candidate = llvm::dyn_cast<llvm::ReturnInst>(&Instruction))
        ReturnInst = Candidate;
  ASSERT_NE(ReturnInst, nullptr);

  auto *ReturnBitCast =
      llvm::dyn_cast<llvm::BitCastInst>(ReturnInst->getReturnValue());
  ASSERT_NE(ReturnBitCast, nullptr);
  auto *Widened = llvm::dyn_cast<llvm::ZExtInst>(ReturnBitCast->getOperand(0));
  ASSERT_NE(Widened, nullptr);
  EXPECT_EQ(Widened->getSrcTy()->getIntegerBitWidth(), 32u);
}

TEST(MedLLVMEmitterPredicatedControl,
     DirectAndIndirectCallsExecuteOnlyOnTheFalseGuardEdge) {
  for (NdOp Opcode : {NdOp::CALL, NdOp::INDIR_CALL}) {
    SCOPED_TRACE(ndOpName(Opcode));
    const std::string Name =
        Opcode == NdOp::CALL ? "predicated_bl" : "predicated_blx";
    MedFunc Func = predicatedControlFunction(Name, Opcode);
    llvm::LLVMContext Context;
    auto Module = MedLLVMEmitter().emit(
        {Func}, Context, Name, Arch::ARM,
        Opcode == NdOp::CALL
            ? std::vector<std::pair<va_t, std::string>>{{0x2000, "callee"}}
            : std::vector<std::pair<va_t, std::string>>{});
    ASSERT_NE(Module, nullptr);
    llvm::Function *Function = verifiedFunction(*Module, Name);
    ASSERT_NE(Function, nullptr);

    auto *Guard = llvm::dyn_cast<llvm::CondBrInst>(
        Function->getEntryBlock().getTerminator());
    ASSERT_NE(Guard, nullptr);
    EXPECT_EQ(Guard->getSuccessor(0)->getName(), "bb_1")
        << "a true ARM skip guard reaches the next guest instruction";
    llvm::BasicBlock *EffectBlock = Guard->getSuccessor(1);
    EXPECT_TRUE(EffectBlock->getName().starts_with("predeffect_"));

    llvm::CallInst *Call = nullptr;
    for (llvm::Instruction &Instruction : *EffectBlock)
      if (auto *Candidate = llvm::dyn_cast<llvm::CallInst>(&Instruction))
        Call = Candidate;
    ASSERT_NE(Call, nullptr) << "the call must survive lowering";
    EXPECT_EQ(Call->getCalledFunction() != nullptr, Opcode == NdOp::CALL);
    auto *Rejoin =
        llvm::dyn_cast<llvm::UncondBrInst>(EffectBlock->getTerminator());
    ASSERT_NE(Rejoin, nullptr);
    EXPECT_EQ(Rejoin->getSuccessor(0), Guard->getSuccessor(0));
  }
}

TEST(MedLLVMEmitterPredicatedControl,
     ConditionalReturnKeepsTheContinuationAndReturnEdgesDistinct) {
  MedFunc Func = predicatedControlFunction("predicated_bx_lr", NdOp::RETURN);
  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::ARM);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  auto *Guard = llvm::dyn_cast<llvm::CondBrInst>(
      Function->getEntryBlock().getTerminator());
  ASSERT_NE(Guard, nullptr);
  EXPECT_EQ(Guard->getSuccessor(0)->getName(), "bb_1");
  EXPECT_TRUE(Guard->getSuccessor(1)->getName().starts_with("predeffect_"));
  EXPECT_TRUE(
      llvm::isa<llvm::ReturnInst>(Guard->getSuccessor(1)->getTerminator()));
}

TEST(MedLLVMEmitterPredicatedControl,
     ZeroGuestAddressDoesNotEraseInstructionProvenance) {
  MedFunc Func =
      predicatedControlFunction("predicated_zero_address", NdOp::RETURN, 0);
  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::ARM);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  auto *Guard = llvm::dyn_cast<llvm::CondBrInst>(
      Function->getEntryBlock().getTerminator());
  ASSERT_NE(Guard, nullptr);
  EXPECT_EQ(Guard->getSuccessor(0)->getName(), "bb_1");
  EXPECT_TRUE(Guard->getSuccessor(1)->getName().starts_with("predeffect_"));
  EXPECT_TRUE(
      llvm::isa<llvm::ReturnInst>(Guard->getSuccessor(1)->getTerminator()));
}

TEST(MedLLVMEmitterPredicatedControl,
     UnresolvedConditionalIndirectBranchFailsLoudlyOnlyWhenSelected) {
  MedFunc Func =
      predicatedControlFunction("predicated_bx_unresolved", NdOp::INDIR_BR);
  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::ARM);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  auto *Guard = llvm::dyn_cast<llvm::CondBrInst>(
      Function->getEntryBlock().getTerminator());
  ASSERT_NE(Guard, nullptr);
  EXPECT_EQ(Guard->getSuccessor(0)->getName(), "bb_1");
  llvm::BasicBlock *Failure = Guard->getSuccessor(1);
  EXPECT_TRUE(llvm::isa<llvm::UnreachableInst>(Failure->getTerminator()));
  bool HasTrap = false;
  for (llvm::Instruction &Instruction : *Failure)
    if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&Instruction)) {
      llvm::Function *Callee = Call->getCalledFunction();
      HasTrap |= Callee && Callee->getIntrinsicID() == llvm::Intrinsic::trap;
    }
  EXPECT_TRUE(HasTrap);
}

TEST(MedLLVMEmitterPredicatedControl,
     UntakenMemoryEffectsDoNotAccessAnySubstituteAddress) {
  for (NdOp Opcode : {NdOp::LOAD, NdOp::STORE}) {
    SCOPED_TRACE(ndOpName(Opcode));
    const std::string Name =
        Opcode == NdOp::LOAD ? "predicated_load" : "predicated_store";
    MedFunc Func = predicatedControlFunction(Name, Opcode);
    llvm::LLVMContext Context;
    auto Module = MedLLVMEmitter().emit({Func}, Context, Name, Arch::ARM);
    ASSERT_NE(Module, nullptr);
    llvm::Function *Function = verifiedFunction(*Module, Name);
    ASSERT_NE(Function, nullptr);

    auto *Guard = llvm::dyn_cast<llvm::CondBrInst>(
        Function->getEntryBlock().getTerminator());
    ASSERT_NE(Guard, nullptr);
    llvm::BasicBlock *SkipBlock = Guard->getSuccessor(0);
    llvm::BasicBlock *EffectBlock = Guard->getSuccessor(1);
    EXPECT_EQ(SkipBlock->getName(), "bb_1");
    EXPECT_TRUE(EffectBlock->getName().starts_with("predeffect_"));

    bool SawGuestLoad = false;
    bool SawGuestStore = false;
    for (llvm::Instruction &Instruction : *EffectBlock) {
      SawGuestLoad |= llvm::isa<llvm::LoadInst>(Instruction);
      SawGuestStore |= llvm::isa<llvm::StoreInst>(Instruction);
    }
    EXPECT_EQ(SawGuestLoad, Opcode == NdOp::LOAD);
    EXPECT_TRUE(SawGuestStore)
        << "a load result is materialized and a store performs its effect";

    for (llvm::Instruction &Instruction : *SkipBlock)
      EXPECT_FALSE((llvm::isa<llvm::LoadInst, llvm::StoreInst>(Instruction)))
          << "the untaken instruction must not touch fallback memory";
  }
}

TEST(MedLLVMEmitterPredicatedControl,
     ResolvedConditionalIndirectBranchKeepsAllTargetsAndItsSkipEdge) {
  constexpr va_t EntryAddress = 0x1000;
  constexpr va_t ContinueAddress = EntryAddress + 4;
  MedFunc Func =
      predicatedControlFunction("predicated_bx_resolved", NdOp::INDIR_BR);
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::ARM);
  MedVar Index = Func.Params[1];
  Func.Blocks[0].Succs = {1, 2, 3, 4};

  for (int Id = 2; Id <= 4; ++Id) {
    MedBlock Target;
    Target.Id = Id;
    Target.StartAddr = EntryAddress + va_t(Id) * 0x10;
    Target.EndAddr = Target.StartAddr + 4;
    Target.Preds = {0};
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Target.StartAddr;
    Target.Ops.push_back(Return);
    Func.Blocks.push_back(std::move(Target));
  }

  JumpTable Table;
  Table.InsnAddr = EntryAddress;
  Table.EntrySize = TRI.PointerSize;
  Table.IndexRegOff = static_cast<int>(Index.RegOff);
  Table.Targets = {Func.Blocks[2].StartAddr, Func.Blocks[3].StartAddr,
                   Func.Blocks[4].StartAddr};
  Table.CaseLabels = {0, 1, 2};
  Func.JumpTables.push_back(std::move(Table));

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::ARM);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  auto *Guard = llvm::dyn_cast<llvm::CondBrInst>(
      Function->getEntryBlock().getTerminator());
  ASSERT_NE(Guard, nullptr);
  EXPECT_EQ(Guard->getSuccessor(0)->getName(), "bb_1")
      << "the skip edge is not a jump-table case";
  auto *Switch =
      llvm::dyn_cast<llvm::SwitchInst>(Guard->getSuccessor(1)->getTerminator());
  ASSERT_NE(Switch, nullptr);
  EXPECT_EQ(Switch->getNumCases(), 3u);
  for (const auto &Case : Switch->cases())
    EXPECT_NE(Case.getCaseSuccessor(), Guard->getSuccessor(0));
}

TEST(MedLLVMJumpTableSelector,
     DuplicateCaseBitPatternsAfterSelectorTruncationFailClosed) {
  constexpr va_t DispatchAddress = 0x3000;
  MedFunc Func;
  Func.Entry = DispatchAddress;
  Func.Name = "duplicate_narrow_jump_table_cases";

  MedVar Index = reg(1, 0, 1, /*RegOff=*/0x40, Arch::X64);
  Func.Params.push_back(Index);

  MedBlock Dispatch;
  Dispatch.Id = 0;
  Dispatch.StartAddr = DispatchAddress;
  Dispatch.EndAddr = DispatchAddress + 1;
  Dispatch.Succs = {1, 2};
  MedOp Branch;
  Branch.Opcode = NdOp::INDIR_BR;
  Branch.Addr = DispatchAddress;
  Branch.addInput(Index);
  Dispatch.Ops.push_back(Branch);

  auto makeReturnBlock = [](int Id, va_t Addr, uint64_t Value) {
    MedBlock Block;
    Block.Id = Id;
    Block.StartAddr = Addr;
    Block.EndAddr = Addr + 1;
    Block.Preds = {0};
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Addr;
    Return.addInput(MedVar::makeConst(Value, 4));
    Block.Ops.push_back(Return);
    return Block;
  };
  Func.Blocks = {std::move(Dispatch), makeReturnBlock(1, 0x3100, 1),
                 makeReturnBlock(2, 0x3200, 2)};

  JumpTable Table;
  Table.InsnAddr = DispatchAddress;
  Table.EntrySize = 1;
  Table.PreScaledIndex = true;
  Table.IndexRegOff = static_cast<int>(Index.RegOff);
  Table.Targets = {0x3100, 0x3200};
  Table.CaseLabels = {0, 256};
  Func.JumpTables.push_back(std::move(Table));
  MedSwitchSelectorPlan Plan;
  Plan.Selector = Index;
  Plan.ResultSize = Index.Size;
  Func.SwitchSelectorPlans.emplace(std::make_pair(DispatchAddress, 0),
                                   std::move(Plan));

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::X64);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  bool SawSwitch = false;
  bool SawTrap = false;
  for (const llvm::BasicBlock &Block : *Function)
    for (const llvm::Instruction &Instruction : Block) {
      SawSwitch |= llvm::isa<llvm::SwitchInst>(Instruction);
      if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Instruction))
        SawTrap |= Call->getIntrinsicID() == llvm::Intrinsic::trap;
    }
  EXPECT_FALSE(SawSwitch);
  EXPECT_TRUE(SawTrap);
}

TEST(MedSwitchNorm, AffineConstantsFollowEmitterWidthCoercion) {
  auto peelDelta = [](NdOp Opcode, uint64_t Constant, uint16_t ConstantSize) {
    MedFunc Func;
    MedVar Source = reg(1, 0, 8, x86reg::RDI, Arch::X64);
    MedVar Index = temp(2, 0, 8, Arch::X64);
    MedBlock Block;
    Block.Id = 0;
    Block.Ops.push_back(binary(Opcode, Index, Source,
                               MedVar::makeConst(Constant, ConstantSize)));
    Func.Blocks.push_back(std::move(Block));

    uint64_t Delta = 0;
    MedVar Peeled = peelAffineSwitchVar(Func, Index, Delta);
    EXPECT_EQ(Peeled.Kind, Source.Kind);
    EXPECT_EQ(Peeled.Id, Source.Id);
    EXPECT_EQ(Peeled.SSAVer, Source.SSAVer);
    EXPECT_EQ(Peeled.Size, Source.Size);
    return Delta;
  };

  // Arithmetic first zero-extends/truncates the constant to the output width.
  // An i8 0xf0 is therefore +240 in an i64 ADD/SUB, not signed -16.
  EXPECT_EQ(peelDelta(NdOp::INT_ADD, 0xf0, 1), UINT64_C(0xffffffffffffff10));
  EXPECT_EQ(peelDelta(NdOp::INT_SUB, 0xf0, 1), UINT64_C(0x00000000000000f0));

  // A full-width bit-pattern keeps its modular two's-complement meaning.
  EXPECT_EQ(peelDelta(NdOp::INT_ADD, UINT64_C(0xfffffffffffffff0), 8),
            UINT64_C(0x10));
  EXPECT_EQ(peelDelta(NdOp::INT_SUB, UINT64_C(0xfffffffffffffff0), 8),
            UINT64_C(0xfffffffffffffff0));
  EXPECT_EQ(peelDelta(NdOp::INT_ADD, UINT64_C(0x8000000000000000), 8),
            UINT64_C(0x8000000000000000));
}

TEST(MedSwitchNorm, StopsAtWidthChangingExtension) {
  MedFunc Func;
  MedVar Narrow = reg(1, 0, 1, x86reg::RAX, Arch::X64);
  MedVar Widened = temp(2, 0, 8, Arch::X64);
  MedVar Index = temp(3, 0, 8, Arch::X64);
  MedBlock Block;
  Block.Id = 0;
  Block.Ops.push_back(unary(NdOp::INT_ZEXT, Widened, Narrow));
  Block.Ops.push_back(
      binary(NdOp::INT_ADD, Index, Widened, MedVar::makeConst(1, 1)));
  Func.Blocks.push_back(std::move(Block));

  uint64_t Delta = 0;
  MedVar Peeled = peelAffineSwitchVar(Func, Index, Delta);
  EXPECT_EQ(Peeled.Kind, Widened.Kind);
  EXPECT_EQ(Peeled.Id, Widened.Id);
  EXPECT_EQ(Peeled.SSAVer, Widened.SSAVer);
  EXPECT_EQ(Peeled.Size, 8u);
  EXPECT_EQ(Delta, UINT64_MAX);
}

TEST(MedSwitchNorm, WidenedSelectorKeepsAllDistinctCaseBitPatterns) {
  constexpr va_t DispatchAddress = 0x6000;
  constexpr size_t CaseCount = 257;
  MedFunc Func;
  Func.Entry = DispatchAddress;
  Func.Name = "widened_jump_table_selector";

  MedVar Narrow = reg(1, 0, 1, x86reg::RDI, Arch::X64);
  MedVar Widened = temp(2, 0, 8, Arch::X64);
  MedVar Index = temp(3, 0, 8, Arch::X64);
  Func.Params.push_back(Narrow);

  MedBlock Dispatch;
  Dispatch.Id = 0;
  Dispatch.StartAddr = DispatchAddress;
  Dispatch.EndAddr = DispatchAddress + 1;
  Dispatch.Ops.push_back(unary(NdOp::INT_ZEXT, Widened, Narrow));
  Dispatch.Ops.push_back(
      binary(NdOp::INT_ADD, Index, Widened, MedVar::makeConst(1, 1)));
  MedOp Branch;
  Branch.Opcode = NdOp::INDIR_BR;
  Branch.Addr = DispatchAddress;
  Branch.addInput(Index);
  Dispatch.Ops.push_back(Branch);

  JumpTable Table;
  Table.InsnAddr = DispatchAddress;
  Table.EntrySize = 8;
  Table.IndexRegOff = static_cast<int>(Narrow.RegOff);
  JumpTableSelectorUseRef Ref;
  Ref.Addr = DispatchAddress;
  Ref.Seq = 0;
  Ref.ExpectedOpcode = NdOp::INT_ADD;
  Ref.Role = JumpTableSelectorUseRef::ValueRole::Output;
  Ref.ExpectedSize = Index.Size;
  Table.SelectorUseRefs.push_back(Ref);

  for (size_t K = 0; K < CaseCount; ++K) {
    const va_t TargetAddress = 0x7000 + static_cast<va_t>(K) * 0x10;
    const int BlockId = static_cast<int>(K + 1);
    Dispatch.Succs.push_back(BlockId);
    Table.Targets.push_back(TargetAddress);

    MedBlock Target;
    Target.Id = BlockId;
    Target.StartAddr = TargetAddress;
    Target.EndAddr = TargetAddress + 1;
    Target.Preds = {0};
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = TargetAddress;
    Return.addInput(MedVar::makeConst(K, 8));
    Target.Ops.push_back(Return);
    Func.Blocks.push_back(std::move(Target));
  }
  Func.Blocks.insert(Func.Blocks.begin(), std::move(Dispatch));
  Func.JumpTables.push_back(Table);
  MedSwitchSelectorPlan Plan;
  Plan.Selector = Index;
  Plan.ResultSize = Index.Size;
  Func.SwitchSelectorPlans.emplace(std::make_pair(DispatchAddress, 0), Plan);

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::X64);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);
  const llvm::SwitchInst *LLVMCaseSwitch = nullptr;
  for (const llvm::BasicBlock &Block : *Function)
    if (const auto *Candidate =
            llvm::dyn_cast<llvm::SwitchInst>(Block.getTerminator())) {
      LLVMCaseSwitch = Candidate;
      break;
    }
  ASSERT_NE(LLVMCaseSwitch, nullptr);
  EXPECT_EQ(LLVMCaseSwitch->getCondition()->getType()->getIntegerBitWidth(),
            64u);
  EXPECT_EQ(LLVMCaseSwitch->getNumCases(), CaseCount);

  MedToHighConverter Converter;
  Func.JumpTables = {Table};
  HighFunc High = Converter.convert(Func, Arch::X64);
  auto HighSwitch = std::find_if(
      High.Body.begin(), High.Body.end(),
      [](const HighStmt &Stmt) { return Stmt.Kind == StmtKind::Switch; });
  ASSERT_NE(HighSwitch, High.Body.end());
  ASSERT_EQ(HighSwitch->Cases.size(), CaseCount);
  std::set<uint64_t> HighCases;
  for (const SwitchCase &Case : HighSwitch->Cases)
    HighCases.insert(Case.Value);
  EXPECT_EQ(HighCases.size(), CaseCount);
  EXPECT_TRUE(HighCases.count(UINT64_MAX));
  EXPECT_TRUE(HighCases.count(255));
}

TEST(MedSwitchNorm, DefinitionIdentityIncludesVariableKind) {
  MedFunc Func;
  MedVar Source = reg(1, 0, 8, x86reg::RDI, Arch::X64);
  MedVar CollidingTemp = temp(6, 0, 8, Arch::X64);
  MedBlock Block;
  Block.Id = 0;
  Block.Ops.push_back(
      binary(NdOp::INT_ADD, CollidingTemp, Source, MedVar::makeConst(3, 8)));
  Func.Blocks.push_back(std::move(Block));

  MedVar Param;
  Param.Kind = MedVar::Param;
  Param.Id = CollidingTemp.Id;
  Param.SSAVer = CollidingTemp.SSAVer;
  Param.Size = CollidingTemp.Size;
  Param.TheArch = Arch::X64;

  uint64_t Delta = 0;
  MedVar Unchanged = peelAffineSwitchVar(Func, Param, Delta);
  EXPECT_EQ(Unchanged.Kind, MedVar::Param);
  EXPECT_EQ(Unchanged.Id, Param.Id);
  EXPECT_EQ(Delta, 0);

  MedVar Peeled = peelAffineSwitchVar(Func, CollidingTemp, Delta);
  EXPECT_EQ(Peeled.Kind, Source.Kind);
  EXPECT_EQ(Peeled.Id, Source.Id);
  EXPECT_EQ(Delta, UINT64_C(0xfffffffffffffffd));
}

TEST(JumpTableHighSelector,
     DuplicateCaseBitPatternsAtSelectorWidthRemainUnresolved) {
  constexpr va_t DispatchAddress = 0x3800;
  MedFunc Func;
  Func.Entry = DispatchAddress;
  Func.Name = "high_duplicate_narrow_jump_table_cases";

  MedVar Index = reg(1, 0, 1, x86reg::RAX, Arch::X64);
  Func.Params.push_back(Index);

  MedBlock Dispatch;
  Dispatch.Id = 0;
  Dispatch.StartAddr = DispatchAddress;
  Dispatch.EndAddr = DispatchAddress + 1;
  Dispatch.Succs = {1, 2};
  MedOp Branch;
  Branch.Opcode = NdOp::INDIR_BR;
  Branch.Addr = DispatchAddress;
  Branch.addInput(Index);
  Dispatch.Ops.push_back(Branch);

  auto makeReturnBlock = [](int Id, va_t Addr, uint64_t Value) {
    MedBlock Block;
    Block.Id = Id;
    Block.StartAddr = Addr;
    Block.EndAddr = Addr + 1;
    Block.Preds = {0};
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Addr;
    Return.addInput(MedVar::makeConst(Value, 4));
    Block.Ops.push_back(Return);
    return Block;
  };
  Func.Blocks = {std::move(Dispatch), makeReturnBlock(1, 0x3810, 1),
                 makeReturnBlock(2, 0x3820, 2)};

  JumpTable Table;
  Table.InsnAddr = DispatchAddress;
  Table.EntrySize = 1;
  Table.PreScaledIndex = true;
  Table.IndexRegOff = static_cast<int>(Index.RegOff);
  Table.Targets = {0x3810, 0x3820};
  Table.CaseLabels = {0, 256};
  MedSwitchSelectorPlan Plan;
  Plan.Selector = Index;
  Plan.ResultSize = Index.Size;
  Func.SwitchSelectorPlans.emplace(std::make_pair(DispatchAddress, 0), Plan);

  MedToHighConverter Converter;
  Func.JumpTables = {Table};
  HighFunc High = Converter.convert(Func, Arch::X64);
  EXPECT_TRUE(std::none_of(
      High.Body.begin(), High.Body.end(),
      [](const HighStmt &Stmt) { return Stmt.Kind == StmtKind::Switch; }));
  EXPECT_TRUE(
      std::any_of(High.Body.begin(), High.Body.end(), [](const HighStmt &Stmt) {
        return Stmt.Kind == StmtKind::Goto && Stmt.GotoTarget == InvalidVA;
      }));
}

static LowFunc scalarAddressModelLowFunc(bool DuplicateOccurrence = false) {
  constexpr va_t AddAddress = 0x3a00;

  LowFunc Low;
  Low.Entry = AddAddress;
  Low.Name =
      DuplicateOccurrence ? "ambiguous_scalar_model" : "exact_scalar_model";

  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = AddAddress;
  Block.EndAddr = AddAddress + 2;

  LowOp Add;
  Add.Opcode = NdOp::INT_ADD;
  Add.Addr = AddAddress;
  Add.Seq = 7;
  Add.Output = NdVar::reg(x86reg::RAX, 4);
  Add.addInput(NdVar::reg(x86reg::RBX, 4));
  Add.addInput(NdVar::reg(x86reg::RCX, 4));
  Block.Ops.push_back(Add);

  if (DuplicateOccurrence) {
    LowOp Duplicate = Add;
    Duplicate.Inputs[0] = Add.Output;
    Block.Ops.push_back(Duplicate);
  }

  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = AddAddress + 1;
  Return.Seq = 0;
  Return.addInput(Add.Output);
  Block.Ops.push_back(Return);
  Low.Blocks.push_back(std::move(Block));

  RelocatedInstructionScalarModelOccurrence Model;
  Model.FieldVA = AddAddress + 1;
  Model.InstructionAddr = AddAddress;
  Model.OpSeq = Add.Seq;
  Model.Width = Add.Output.Size;
  Model.OutputOpcode = Add.Opcode;
  Model.OutputWitness = Add.Output;
  Low.RelocatedInstructionScalarModelOccurrences.push_back(Model);
  return Low;
}

TEST(LowToMedScalarAddressModel,
     ExactSourceOccurrenceBindsTheSurvivingFullOutputLane) {
  MedFunc Med =
      LowToMedConverter().convert(scalarAddressModelLowFunc(), Arch::X86);

  ASSERT_EQ(Med.ScalarAddressModels.size(), 1u);
  const MedVar &Value = Med.ScalarAddressModels.front().Value;
  EXPECT_EQ(Value.Kind, MedVar::Reg);
  EXPECT_EQ(Value.TheArch, Arch::X86);
  EXPECT_EQ(Value.RegOff, x86reg::RAX);
  EXPECT_EQ(Value.Size, 4u);
}

TEST(LowToMedScalarAddressModel,
     SourceIdentityOrFullOutputLaneMismatchDoesNotBind) {
  auto expectUnbound = [](auto Mutate) {
    LowFunc Low = scalarAddressModelLowFunc();
    Mutate(Low.RelocatedInstructionScalarModelOccurrences.front());
    MedFunc Med = LowToMedConverter().convert(Low, Arch::X86);
    EXPECT_TRUE(Med.ScalarAddressModels.empty());
  };

  expectUnbound([](auto &Model) { Model.InstructionAddr += 1; });
  expectUnbound([](auto &Model) { Model.OpSeq += 1; });
  expectUnbound([](auto &Model) { Model.OutputOpcode = NdOp::INT_SUB; });
  expectUnbound([](auto &Model) { Model.Width = 2; });
  expectUnbound(
      [](auto &Model) { Model.OutputWitness = NdVar::reg(x86reg::RDX, 4); });
  expectUnbound(
      [](auto &Model) { Model.OutputWitness = NdVar::tmp(0xdead, 4); });
}

TEST(LowToMedScalarAddressModel,
     DuplicateExactSourceOccurrenceIsAmbiguousAndDoesNotBind) {
  MedFunc Med =
      LowToMedConverter().convert(scalarAddressModelLowFunc(true), Arch::X86);
  EXPECT_TRUE(Med.ScalarAddressModels.empty());
}

TEST(MedLLVMScalarAddressModel,
     ExactSSAEmitsModelZeroWithoutChangingSameRegisterSuccessor) {
  MedFunc Func;
  Func.Entry = 0x3b00;
  Func.Name = "exact_scalar_model_llvm";

  MedVar Certified = reg(1, 1, 4, x86reg::RAX, Arch::X86);
  MedVar Ordinary = reg(1, 2, 4, x86reg::RAX, Arch::X86);
  MedVar Sum = temp(2, 0, 4, Arch::X86);

  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.EndAddr = Func.Entry + 3;

  MedOp CertifiedAdd =
      binary(NdOp::INT_ADD, Certified, MedVar::makeConst(10, 4),
             MedVar::makeConst(20, 4));
  CertifiedAdd.Addr = Func.Entry;
  CertifiedAdd.OriginSeq = 7;
  Block.Ops.push_back(CertifiedAdd);

  MedOp OrdinaryAdd = binary(NdOp::INT_ADD, Ordinary, MedVar::makeConst(10, 4),
                             MedVar::makeConst(20, 4));
  OrdinaryAdd.Addr = Func.Entry + 1;
  OrdinaryAdd.OriginSeq = 0;
  Block.Ops.push_back(OrdinaryAdd);

  Block.Ops.push_back(binary(NdOp::INT_ADD, Sum, Certified, Ordinary));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Func.Entry + 2;
  Return.addInput(Sum);
  Block.Ops.push_back(Return);
  Func.Blocks.push_back(std::move(Block));
  Func.ScalarAddressModels.push_back(
      {RelocatedInstructionScalarModelOccurrence::ModelKind::I386ELFGOTBaseZero,
       Certified});

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::X86);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  bool CertifiedStoredZero = false;
  bool CertifiedStoredThirty = false;
  bool OrdinaryStoredThirty = false;
  for (const llvm::BasicBlock &LLVMBlock : *Function)
    for (const llvm::Instruction &Instruction : LLVMBlock) {
      const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Instruction);
      if (!Store)
        continue;
      const auto *Stored =
          llvm::dyn_cast<llvm::ConstantInt>(Store->getValueOperand());
      const llvm::Value *Storage =
          Store->getPointerOperand()->stripPointerCasts();
      if (!Stored || !Storage)
        continue;
      if (Storage->getName() == "EAX.1") {
        CertifiedStoredZero |= Stored->isZero();
        CertifiedStoredThirty |= Stored->getZExtValue() == 30;
      }
      if (Storage->getName() == "EAX.2")
        OrdinaryStoredThirty |= Stored->getZExtValue() == 30;
    }
  EXPECT_TRUE(CertifiedStoredZero);
  EXPECT_FALSE(CertifiedStoredThirty);
  EXPECT_TRUE(OrdinaryStoredThirty)
      << "the certified add is model zero, while an equal ordinary add at a "
         "new SSA version retains 10 + 20 semantics";
}

TEST(MedLLVMEmitterConstants, NarrowSignExtendedScalarKeepsItsLowBitPattern) {
  MedFunc Func;
  Func.Entry = 0x3c00;
  Func.Name = "narrow_sign_extended_scalar";

  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.EndAddr = Func.Entry + 2;

  const uint64_t SignExtendedMinusTwenty =
      static_cast<uint64_t>(static_cast<int64_t>(-20));
  Block.Ops.push_back(
      binary(NdOp::INT_ADD, temp(1, 0, 4, Arch::X86),
             MedVar::makeConst(SignExtendedMinusTwenty, 4,
                               ConstantAddressProvenance::Scalar),
             MedVar::makeConst(1, 4, ConstantAddressProvenance::Scalar)));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Func.Entry + 1;
  Block.Ops.push_back(Return);
  Func.Blocks.push_back(std::move(Block));

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::X86);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  bool StoredExpectedLowBits = false;
  for (const llvm::BasicBlock &LLVMBlock : *Function)
    for (const llvm::Instruction &Instruction : LLVMBlock) {
      const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Instruction);
      const auto *Stored =
          Store ? llvm::dyn_cast<llvm::ConstantInt>(Store->getValueOperand())
                : nullptr;
      StoredExpectedLowBits |= Stored && Stored->getBitWidth() == 32 &&
                               Stored->getZExtValue() == UINT64_C(0xffffffed);
    }
  EXPECT_TRUE(StoredExpectedLowBits);
}

TEST(MedLLVMEmitterConstants, NarrowUnsignedPhiConstantKeepsItsLowBitPattern) {
  constexpr va_t EntryAddress = 0x3d00;
  constexpr va_t LeftAddress = EntryAddress + 0x10;
  constexpr va_t RightAddress = EntryAddress + 0x20;
  constexpr va_t MergeAddress = EntryAddress + 0x30;

  MedFunc Func;
  Func.Entry = EntryAddress;
  Func.Name = "narrow_unsigned_phi_constant";
  MedVar Condition = reg(1, 0, 8, x86reg::RDI, Arch::X64);
  Func.Params.push_back(Condition);

  MedBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = EntryAddress;
  Entry.EndAddr = EntryAddress + 1;
  Entry.Succs = {1, 2};
  MedOp Split;
  Split.Opcode = NdOp::COND_BR;
  Split.addInput(MedVar::makeConst(LeftAddress, 8));
  Split.addInput(Condition);
  Entry.Ops.push_back(std::move(Split));

  auto makePredecessor = [&](int Id, va_t Address) {
    MedBlock Block;
    Block.Id = Id;
    Block.StartAddr = Address;
    Block.EndAddr = Address + 1;
    Block.Preds = {0};
    Block.Succs = {3};
    MedOp Branch;
    Branch.Opcode = NdOp::BRANCH;
    Branch.addInput(MedVar::makeConst(MergeAddress, 8));
    Block.Ops.push_back(std::move(Branch));
    return Block;
  };

  MedBlock Merge;
  Merge.Id = 3;
  Merge.StartAddr = MergeAddress;
  Merge.EndAddr = MergeAddress + 1;
  Merge.Preds = {1, 2};
  MedVar Merged = temp(2, 0, 4, Arch::X64);
  PhiNode Phi;
  Phi.Output = Merged;
  Phi.Args = {{1, MedVar::makeConst(UINT64_C(0x9e3779b9), 4,
                                    ConstantAddressProvenance::Scalar)},
              {2, MedVar::makeConst(0, 4, ConstantAddressProvenance::Scalar)}};
  Merge.Phis.push_back(std::move(Phi));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = MergeAddress;
  Merge.Ops.push_back(Return);

  Func.Blocks = {std::move(Entry), makePredecessor(1, LeftAddress),
                 makePredecessor(2, RightAddress), std::move(Merge)};

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, Func.Name, Arch::X64);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Func.Name);
  ASSERT_NE(Function, nullptr);

  bool StoredExpectedLowBits = false;
  for (const llvm::BasicBlock &LLVMBlock : *Function)
    for (const llvm::Instruction &Instruction : LLVMBlock) {
      const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Instruction);
      const auto *Stored =
          Store ? llvm::dyn_cast<llvm::ConstantInt>(Store->getValueOperand())
                : nullptr;
      StoredExpectedLowBits |= Stored && Stored->getBitWidth() == 32 &&
                               Stored->getZExtValue() == UINT64_C(0x9e3779b9);
    }
  EXPECT_TRUE(StoredExpectedLowBits);
}

TEST(MedLLVMEmitterReturn,
     ProjectsCrossBlockYmmParentToTheDeclaredXmmAbiWidth) {
  constexpr Arch TheArch = Arch::X64;
  constexpr va_t EntryAddress = 0x4100;
  constexpr va_t ConsumerAddress = 0x4110;

  LowFunc Low;
  Low.Entry = EntryAddress;
  Low.Name = "cross_block_scalar_xmm_return_with_ymm_consumer";
  Low.Blocks.resize(2);

  LowBlock &Writer = Low.Blocks[0];
  Writer.Id = 0;
  Writer.StartAddr = EntryAddress;
  Writer.EndAddr = EntryAddress + 4;
  Writer.Succs = {1};

  // A legacy/scalar XMM write preserves the upper YMM half.  The Low-to-Med
  // alias repair must therefore keep a 32-byte parent for the real YMM use in
  // the successor; the function return below must not expose that physical
  // container when the recovered ABI declares only XMM0's low 16 bytes.
  LowOp ScalarWrite;
  ScalarWrite.Opcode = NdOp::COPY;
  ScalarWrite.Addr = EntryAddress;
  ScalarWrite.Output = NdVar::reg(x86reg::XMM0, 4);
  ScalarWrite.addInput(NdVar::scalar(UINT64_C(0x3f800000), 4));
  Writer.Ops.push_back(ScalarWrite);

  LowBlock &Consumer = Low.Blocks[1];
  Consumer.Id = 1;
  Consumer.StartAddr = ConsumerAddress;
  Consumer.EndAddr = ConsumerAddress + 4;
  Consumer.Preds = {0};

  LowOp WideStore;
  WideStore.Opcode = NdOp::STORE;
  WideStore.Addr = ConsumerAddress;
  WideStore.addInput(NdVar::reg(x86reg::RDI, 8));
  WideStore.addInput(NdVar::reg(x86reg::XMM0, 32));
  Consumer.Ops.push_back(WideStore);

  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = ConsumerAddress + 1;
  Consumer.Ops.push_back(Return);

  MedFunc Med = LowToMedConverter().convert(Low, TheArch);
  Med.ReturnType = NdType::makeFloat(8);

  bool SawWideParent = false;
  bool SawWideConsumer = false;
  for (const MedBlock &Block : Med.Blocks)
    for (const MedOp &Op : Block.Ops) {
      SawWideParent |= Op.Output.Kind == MedVar::Reg &&
                       Op.Output.RegOff == x86reg::XMM0 && Op.Output.Size == 32;
      if (Op.Opcode == NdOp::STORE)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          SawWideConsumer |= Op.Inputs[I].Size == 32;
    }
  ASSERT_TRUE(SawWideParent)
      << "the preserving scalar write must still merge into its YMM parent";
  ASSERT_TRUE(SawWideConsumer)
      << "the successor's true YMM consumer must retain all 32 bytes";

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Med}, Context, Med.Name, TheArch);
  ASSERT_NE(Module, nullptr);
  llvm::Function *Function = verifiedFunction(*Module, Med.Name);
  ASSERT_NE(Function, nullptr);
  ASSERT_TRUE(Function->getReturnType()->isVectorTy());
  EXPECT_EQ(Function->getReturnType()->getPrimitiveSizeInBits(), 128u);

  bool SawProjectedReturn = false;
  bool SawI256Store = false;
  for (const llvm::BasicBlock &Block : *Function)
    for (const llvm::Instruction &Instruction : Block) {
      if (const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(&Instruction)) {
        ASSERT_NE(Ret->getReturnValue(), nullptr);
        SawProjectedReturn |=
            Ret->getReturnValue()->getType() == Function->getReturnType();
      }
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Instruction))
        SawI256Store |= Store->getValueOperand()->getType()->isIntegerTy(256);
    }
  EXPECT_TRUE(SawProjectedReturn);
  EXPECT_TRUE(SawI256Store)
      << "the ABI projection must not narrow a real YMM consumer";
}

TEST(LowToMedSelectorOccurrence,
     ChangedSourceOpcodeDoesNotBindAStaleOperandRole) {
  auto makeLow = [](bool OpcodeMismatch) {
    LowFunc Low;
    Low.Entry = 0x4000;
    Low.Name = OpcodeMismatch ? "changed_selector_occurrence"
                              : "surviving_selector_occurrence";

    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = 0x4000;
    Block.EndAddr = 0x4011;
    LowOp Selector;
    Selector.Opcode = OpcodeMismatch ? NdOp::COPY : NdOp::INT_ADD;
    Selector.Addr = 0x4000;
    Selector.Seq = 7;
    Selector.Output = NdVar::tmp(0x1000, 8);
    Selector.addInput(NdVar::reg(x86reg::RDI, 8));
    if (!OpcodeMismatch)
      Selector.addInput(NdVar::scalar(2, 8));
    Block.Ops.push_back(Selector);
    LowOp Return;
    Return.Opcode = NdOp::INDIR_BR;
    Return.Addr = 0x4010;
    Return.Seq = 0;
    Return.addInput(Selector.Output);
    Block.Ops.push_back(Return);
    Low.Blocks.push_back(std::move(Block));

    JumpTable Table;
    Table.InsnAddr = 0x4010;
    JumpTableSelectorUseRef Ref;
    Ref.Addr = Selector.Addr;
    Ref.Seq = Selector.Seq;
    Ref.ExpectedOpcode = NdOp::INT_ADD;
    Ref.Role = JumpTableSelectorUseRef::ValueRole::Input;
    Ref.InputNo = 0;
    Ref.ExpectedSize = Selector.Inputs[0].Size;
    Table.SelectorUseRefs.push_back(Ref);
    Low.JumpTables.push_back(std::move(Table));
    return Low;
  };

  MedFunc Changed = LowToMedConverter().convert(makeLow(true), Arch::X64);
  EXPECT_TRUE(Changed.SwitchSelectorPlans.empty())
      << "COPY at the same Addr/Seq must not satisfy an INT_ADD use-ref";

  MedFunc Surviving = LowToMedConverter().convert(makeLow(false), Arch::X64);
  auto It = Surviving.SwitchSelectorPlans.find({0x4010, 0});
  ASSERT_NE(It, Surviving.SwitchSelectorPlans.end());
  EXPECT_EQ(It->second.PlanKind, MedSwitchSelectorPlan::Kind::Direct);
  EXPECT_EQ(It->second.Selector.Size, 8u);
}

TEST(LowToMedSelectorOccurrence, ClonedDispatchersBindTheirOwnSSAValues) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool ChangeSecond : {false, true}) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(ChangeSecond);
        const auto &TRI = getTargetRegInfo(Architecture);
        const auto Args = TRI.integerParamRegs(Format);
        ASSERT_GE(Args.size(), 3u);
        LowFunc Low;
        Low.Entry = 0x4000;
        Low.Name = "cloned_dispatchers";
        Low.Blocks.resize(7);
        const va_t Addresses[] = {0x4000, 0x4100, 0x4200, 0x4300,
                                  0x4300, 0x4400, 0x4500};
        for (int I = 0; I < 7; ++I) {
          Low.Blocks[I].Id = I;
          Low.Blocks[I].StartAddr = Addresses[I];
          Low.Blocks[I].EndAddr = Addresses[I] + 1;
        }
        auto append = [&](int Block, NdOp Opcode, NdVar Output,
                          std::initializer_list<NdVar> Inputs, int Sequence) {
          LowOp Op;
          Op.Addr = Addresses[Block];
          Op.Seq = Sequence;
          Op.Opcode = Opcode;
          Op.Output = Output;
          for (NdVar Input : Inputs)
            Op.addInput(Input);
          Low.Blocks[Block].Ops.push_back(Op);
        };
        const NdVar Condition = NdVar::tmp(0x1000, 1);
        append(0, NdOp::INT_NOTEQUAL, Condition,
               {NdVar::reg(Args[2], 8), NdVar::scalar(0, 8)}, 0);
        append(0, NdOp::COND_BR, {}, {NdVar::cst(0x4200, 8), Condition}, 1);
        Low.Blocks[0].Succs = {1, 2};
        const NdVar Carrier = NdVar::reg(TRI.IntReturnReg, 8);
        for (int I = 1; I <= 2; ++I) {
          append(I, NdOp::COPY, Carrier, {NdVar::reg(Args[I - 1], 8)}, 0);
          append(I, NdOp::BRANCH, {}, {NdVar::cst(0x4300, 8)}, 1);
          Low.Blocks[I].Preds = {0};
          Low.Blocks[I].Succs = {I + 2};
        }
        for (int I = 3; I <= 4; ++I) {
          const NdVar Selector = NdVar::tmp(0x1000, 8);
          append(I, ChangeSecond && I == 4 ? NdOp::INT_OR : NdOp::INT_AND,
                 Selector, {Carrier, NdVar::scalar(1, 8)}, 0);
          append(I, NdOp::INDIR_BR, {}, {Selector}, 1);
          Low.Blocks[I].Preds = {I - 2};
          Low.Blocks[I].Succs = {5, 6};
        }
        for (int I = 5; I <= 6; ++I) {
          append(I, NdOp::RETURN, {}, {NdVar::scalar(710 + I - 5, 8)}, 0);
          Low.Blocks[I].Preds = {3, 4};
        }
        JumpTable Table;
        Table.InsnAddr = 0x4300;
        Table.Targets = {0x4400, 0x4500};
        Table.CaseLabels = {0, 1};
        JumpTableSelectorUseRef Ref;
        Ref.Addr = 0x4300;
        Ref.Seq = 0;
        Ref.ExpectedOpcode = NdOp::INT_AND;
        Ref.Role = JumpTableSelectorUseRef::ValueRole::Output;
        Ref.ExpectedSize = 8;
        Table.SelectorUseRefs.push_back(Ref);
        Low.JumpTables.push_back(Table);

        MedFunc Med = LowToMedConverter().convert(Low, Architecture, Format);
        ASSERT_EQ(Med.SwitchSelectorPlans.size(), ChangeSecond ? 1u : 2u);
        for (const auto &[Occurrence, Plan] : Med.SwitchSelectorPlans) {
          EXPECT_EQ(Occurrence.first, 0x4300u);
          EXPECT_EQ(Plan.PlanKind, MedSwitchSelectorPlan::Kind::Direct);
          EXPECT_EQ(Plan.ResultSize, 8u);
        }
        if (ChangeSecond)
          continue;
        const auto First = Med.SwitchSelectorPlans.begin();
        const auto Second = std::next(First);
        EXPECT_NE(First->first.second, Second->first.second);
        EXPECT_NE(std::make_pair(First->second.Selector.Id,
                                 First->second.Selector.SSAVer),
                  std::make_pair(Second->second.Selector.Id,
                                 Second->second.Selector.SSAVer));
        llvm::LLVMContext Context;
        auto Module = MedLLVMEmitter().emit({Med}, Context, Low.Name,
                                            Architecture, {}, nullptr, Format);
        ASSERT_NE(Module, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
        llvm::Function *Function = Module->getFunction(Low.Name);
        ASSERT_NE(Function, nullptr);
        unsigned Switches = 0;
        for (const llvm::BasicBlock &Block : *Function)
          if (const auto *Switch =
                  llvm::dyn_cast<llvm::SwitchInst>(Block.getTerminator())) {
            ++Switches;
            EXPECT_EQ(Switch->getNumCases(), 2u);
          }
        EXPECT_EQ(Switches, 2u);
      }
}

MedFunc convertIntegerStackInput(Arch A, BinaryFormat Format, int64_t Offset,
                                 unsigned Bytes, bool Spill, bool Mutable) {
  const auto &TRI = getTargetRegInfo(A);
  auto Regs = TRI.integerParamRegs(Format);
  LowFunc Low;
  Low.Entry = 0x9100;
  Low.Name = "integer_stack_input";
  Low.Blocks.resize(1);
  auto &B = Low.Blocks.front();
  B.Id = 0;
  B.StartAddr = Low.Entry;
  const unsigned W = TRI.PointerSize;
  const auto SP = NdVar::reg(TRI.StackPointer, W);
  unsigned Next = 1;
  auto Emit = [&](NdOp Opcode, NdVar Output,
                  std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = Low.Entry + B.Ops.size();
    for (auto Input : Inputs)
      Op.addInput(Input);
    B.Ops.push_back(Op);
  };
  Emit(NdOp::INT_SUB, SP, {SP, NdVar::cst(0x38, W)});
  const auto Local = NdVar::tmp(Next++, W);
  if (Spill) {
    Emit(NdOp::INT_ADD, Local, {SP, NdVar::cst(0x18, W)});
    Emit(NdOp::STORE, {}, {Local, NdVar::reg(Regs.front(), W)});
  }
  const auto Address = NdVar::tmp(Next++, W);
  Emit(NdOp::INT_ADD, Address, {SP, NdVar::cst(Offset + 0x38, W)});
  auto Value = NdVar::tmp(Next++, Bytes);
  Emit(NdOp::LOAD, Value, {Address});
  if (Mutable) {
    const auto Updated = NdVar::tmp(Next++, Bytes);
    Emit(NdOp::INT_ADD, Updated, {Value, NdVar::cst(17, Bytes)});
    Emit(NdOp::STORE, {}, {Address, Updated});
    Value = NdVar::tmp(Next++, Bytes);
    Emit(NdOp::LOAD, Value, {Address});
  }
  if (Spill) {
    const auto Reload = NdVar::tmp(Next++, W);
    Emit(NdOp::LOAD, Reload, {Local});
    const auto Sum = NdVar::tmp(Next++, W);
    Emit(NdOp::INT_ADD, Sum, {Reload, Value});
    Value = Sum;
  }
  Emit(NdOp::COPY, NdVar::reg(TRI.IntReturnReg, Value.Size), {Value});
  Emit(NdOp::INT_ADD, SP, {SP, NdVar::cst(0x38, W)});
  Emit(NdOp::RETURN, {}, {NdVar::reg(TRI.IntReturnReg, Value.Size)});
  B.EndAddr = Low.Entry + B.Ops.size();
  return LowToMedConverter().convert(Low, A, Format);
}

TEST(LowToMedIntegerStackABI, ConventionOwnsRegisterPrefixAndEntryOffset) {
  struct Case {
    Arch A;
    BinaryFormat Format;
    int64_t FirstOffset;
    unsigned RegisterCount;
  };
  for (auto C : {Case{Arch::X64, BinaryFormat::COFF, 40, 4},
                 Case{Arch::X64, BinaryFormat::ELF, 8, 6},
                 Case{Arch::AArch64, BinaryFormat::ELF, 0, 8},
                 Case{Arch::ARM, BinaryFormat::ELF, 0, 4}})
    for (bool Spill : {false, true})
      for (unsigned Slot : {0u, 1u}) {
        SCOPED_TRACE(testing::Message() << int(C.A) << ':' << int(C.Format)
                                        << ':' << Spill << ':' << Slot);
        const auto &TRI = getTargetRegInfo(C.A);
        auto Med = convertIntegerStackInput(
            C.A, C.Format, C.FirstOffset + Slot * TRI.PointerSize,
            TRI.PointerSize, Spill, false);
        ASSERT_EQ(Med.Params.size(), C.RegisterCount + Slot + 1);
        auto Regs = TRI.integerParamRegs(C.Format);
        for (unsigned I = 0; I < C.RegisterCount; ++I)
          EXPECT_EQ(Med.Params[I].RegOff, Regs[I]);
        const auto &Last = Med.Params.back();
        EXPECT_EQ(Last.Id, C.RegisterCount + Slot);
        EXPECT_EQ(Last.RegOff, kNoParamReg);
        EXPECT_TRUE(Med.MutableStackParamHomes.empty());
        EXPECT_TRUE(verifyMedFunc(Med, "integer-stack-abi"));
      }
}

TEST(LowToMedIntegerStackABI, Win64HomeAreaIsNotAnIncomingStackParameter) {
  for (int64_t Offset : {8, 16, 24, 32}) {
    auto Med = convertIntegerStackInput(Arch::X64, BinaryFormat::COFF, Offset,
                                        8, false, false);
    for (const auto &P : Med.Params)
      EXPECT_NE(P.RegOff, kNoParamReg) << Offset;
  }
}

TEST(LowToMedIntegerStackABI, AlignedWideReadsComposeEveryIncomingSlot) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(testing::Message()
                   << int(Architecture) << ':' << int(Format));
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto Layout = TRI.integerArgumentLayout(Format);
      const unsigned Slots =
          Architecture == Arch::X86 ? 0 : Layout.Registers.size();
      auto Function =
          convertIntegerStackInput(Architecture, Format, Layout.EntryStackBase,
                                   2 * Layout.SlotBytes, false, false);
      ASSERT_EQ(Function.Params.size(), Slots + 2);
      bool SawComposition = false;
      for (const auto &Block : Function.Blocks)
        for (const auto &Op : Block.Ops) {
          EXPECT_NE(Op.Opcode, NdOp::LOAD);
          if (Op.Opcode != NdOp::CONCAT)
            continue;
          ASSERT_EQ(Op.NumInputs, 2u);
          EXPECT_EQ(Op.Inputs[0].Kind, MedVar::Param);
          EXPECT_EQ(Op.Inputs[0].Id, Slots + 1);
          EXPECT_EQ(Op.Inputs[1].Kind, MedVar::Param);
          EXPECT_EQ(Op.Inputs[1].Id, Slots);
          EXPECT_EQ(Op.Inputs[0].Size, Layout.SlotBytes);
          EXPECT_EQ(Op.Inputs[1].Size, Layout.SlotBytes);
          SawComposition = true;
        }
      EXPECT_TRUE(SawComposition);
      EXPECT_TRUE(verifyMedFunc(Function, "wide-incoming-stack-read"));
    }
}

TEST(LowToMedIntegerStackABI, WideMutableAndStraddlingReadsSeedEveryHome) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Mutable : {false, true}) {
        SCOPED_TRACE(testing::Message() << int(Architecture) << ':'
                                        << int(Format) << ':' << Mutable);
        const auto Layout =
            getTargetRegInfo(Architecture).integerArgumentLayout(Format);
        const unsigned Slots = Mutable ? 2 : 3;
        const unsigned Registers =
            Architecture == Arch::X86 ? 0 : Layout.Registers.size();
        auto Function = convertIntegerStackInput(
            Architecture, Format, Layout.EntryStackBase + (Mutable ? 0 : 1),
            2 * Layout.SlotBytes, false, Mutable);
        ASSERT_EQ(Function.Params.size(), Registers + Slots);
        std::vector<std::pair<int, int64_t>> Expected;
        for (unsigned I = 0; I < Slots; ++I)
          Expected.emplace_back(Registers + I,
                                Layout.EntryStackBase + I * Layout.SlotBytes);
        EXPECT_EQ(Function.MutableStackParamHomes, Expected);
        bool SawRead = false;
        for (const auto &Block : Function.Blocks)
          for (const auto &Op : Block.Ops)
            SawRead |= Op.Opcode == NdOp::LOAD;
        EXPECT_TRUE(SawRead);
        EXPECT_TRUE(verifyMedFunc(Function, "wide-mutable-stack-read"));
      }
}

TEST(LowToMedIntegerStackABI, Win64SubslotRetainsTheFifthParameterIdentity) {
  auto Med = convertIntegerStackInput(Arch::X64, BinaryFormat::COFF, 43, 2,
                                      false, false);
  ASSERT_EQ(Med.Params.size(), 5u);
  bool SawSlice = false;
  for (const auto &B : Med.Blocks)
    for (const auto &Op : B.Ops)
      if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
          Op.Inputs[0].Kind == MedVar::Param) {
        EXPECT_EQ(Op.Inputs[0].Id, 4);
        EXPECT_EQ(Op.Inputs[1].ConstVal, 3u);
        SawSlice = true;
      }
  EXPECT_TRUE(SawSlice);
}

TEST(LowToMedIntegerStackABI, Win64MutableHomeUsesThePhysicalEntryOffset) {
  auto Med = convertIntegerStackInput(Arch::X64, BinaryFormat::COFF, 40, 8,
                                      false, true);
  ASSERT_EQ(Med.Params.size(), 5u);
  EXPECT_EQ(Med.MutableStackParamHomes,
            (std::vector<std::pair<int, int64_t>>{{4, 40}}));
}

TEST(MedParamTypes, StackPointerRolesUseSlotIdentityAndAddressSpace) {
  for (unsigned Mode = 0; Mode < 4; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.CC = CallingConv::Win64;
    Func.Entry = 0x9700;
    Func.Name = "stack_parameter_pointer";
    Func.Blocks.resize(1);
    Func.Blocks[0].Id = 0;
    for (int Id : {4, 5}) {
      MedVar Param;
      Param.Kind = MedVar::Param;
      Param.Id = Id;
      Param.RegOff = kNoParamReg;
      Param.Size = 8;
      Param.TheArch = Arch::X64;
      Func.Params.push_back(Param);
    }
    auto Pointer = Func.Params[0];
    if (Mode == 3)
      Pointer.Size = 4;
    auto Address = Pointer;
    if (Mode == 1) {
      Address = temp(10, 1, 8, Arch::X64);
      Func.Blocks[0].Ops.push_back(
          binary(NdOp::INT_ADD, Address, Pointer, MedVar::makeConst(8, 8)));
    }
    auto Load = unary(NdOp::LOAD, temp(11, 1, 8, Arch::X64), Address);
    if (Mode == 2)
      Load.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
    Func.Blocks[0].Ops.push_back(Load);
    inferMedTypes(Func, Arch::X64);
    ASSERT_EQ(Func.TypedParams.size(), 2u);
    EXPECT_EQ(Func.TypedParams[0].Type->Kind,
              Mode < 2 ? NdTypeKind::Ptr : NdTypeKind::Int);
    EXPECT_EQ(Func.TypedParams[1].Type->Kind, NdTypeKind::Int);
  }
}

TEST(MedParamTypes, AnX86AccessAddsAnIndexToItsBasePointer) {
  // `movzx eax, byte [rdi+rsi]` adds its index register to its base: of
  // two incoming words one is the pointer, the base, unless the code uses
  // only the index as an address elsewhere. A sum another instruction
  // computed keeps either word a pointer.
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.CC = CallingConv::Win64;
    Func.Entry = 0x9800;
    Func.Name = "indexed_byte";
    Func.Blocks.resize(1);
    Func.Blocks[0].Id = 0;
    for (int Id : {4, 5}) {
      MedVar Param;
      Param.Kind = MedVar::Param;
      Param.Id = Id;
      Param.RegOff = kNoParamReg;
      Param.Size = 8;
      Param.TheArch = Arch::X64;
      Func.Params.push_back(Param);
    }
    const MedVar Base = Func.Params[0], Index = Func.Params[1];
    const MedVar Address = temp(10, 1, 8, Arch::X64);
    MedOp Add = binary(NdOp::INT_ADD, Address, Base, Index);
    Add.Addr = Mode == 2 ? 0x9804 : 0x9808;
    MedOp Load = unary(NdOp::LOAD, temp(11, 1, 1, Arch::X64), Address);
    Load.Addr = 0x9808;
    Func.Blocks[0].Ops.push_back(Add);
    Func.Blocks[0].Ops.push_back(Load);
    if (Mode == 1) {
      MedOp Alone = unary(NdOp::LOAD, temp(12, 1, 8, Arch::X64), Index);
      Alone.Addr = 0x980C;
      Func.Blocks[0].Ops.push_back(Alone);
    }
    inferMedTypes(Func, Arch::X64);
    ASSERT_EQ(Func.TypedParams.size(), 2u);
    EXPECT_EQ(Func.TypedParams[0].Type->Kind,
              Mode == 1 ? NdTypeKind::Int : NdTypeKind::Ptr);
    EXPECT_EQ(Func.TypedParams[1].Type->Kind,
              Mode == 0 ? NdTypeKind::Int : NdTypeKind::Ptr);
  }
}

TEST(MedParamTypes, AWordAddedToAConstantAddressIsItsOffset) {
  // `movzx eax, byte [table+rcx]` reads an object the code holds the address
  // of: the incoming word is the offset into it. Added to a number, the word
  // is the pointer and the number a displacement. The access may read the
  // sum through a copy of it, and a register may hold the address, as
  // `lea rax, [rip+table]` leaves it for `movzx eax, byte [rdi+rax]`.
  enum {
    ToAnAddress,
    ToANumber,
    ThroughACopy,
    AlsoAlone,
    ToAHeldAddress,
    ToAHeldNumber,
    // A register whose number a temporary that holds an address shares.
    ToAnotherValue,
    Modes
  };
  for (unsigned Mode = 0; Mode < Modes; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.CC = CallingConv::Win64;
    Func.Entry = 0x9800;
    Func.Name = "indexed_table";
    Func.Blocks.resize(1);
    Func.Blocks[0].Id = 0;
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = 4;
    Param.RegOff = kNoParamReg;
    Param.Size = 8;
    Param.TheArch = Arch::X64;
    Func.Params.push_back(Param);
    const bool Number = Mode == ToANumber || Mode == ToAHeldNumber;
    MedVar Fixed =
        MedVar::makeConst(0x140003000, 8,
                          Number ? ConstantAddressProvenance::Scalar
                                 : ConstantAddressProvenance::DataAddress);
    if (Mode == ToAHeldAddress || Mode == ToAHeldNumber ||
        Mode == ToAnotherValue) {
      const MedVar Held = temp(14, 1, 8, Arch::X64);
      MedOp Hold = unary(NdOp::COPY, Held, Fixed);
      Hold.Addr = 0x9804;
      Func.Blocks[0].Ops.push_back(Hold);
      Fixed = Held;
      if (Mode == ToAnotherValue)
        Fixed.Kind = MedVar::Reg;
    }
    const MedVar Sum = temp(10, 1, 8, Arch::X64);
    MedOp Add = Mode == ToAHeldAddress
                    ? binary(NdOp::INT_ADD, Sum, Param, Fixed)
                    : binary(NdOp::INT_ADD, Sum, Fixed, Param);
    Add.Addr = 0x9808;
    Func.Blocks[0].Ops.push_back(Add);
    MedVar Address = Sum;
    if (Mode == ThroughACopy) {
      Address = temp(13, 1, 8, Arch::X64);
      MedOp Copy = unary(NdOp::COPY, Address, Sum);
      Copy.Addr = 0x9808;
      Func.Blocks[0].Ops.push_back(Copy);
    }
    MedOp Load = unary(NdOp::LOAD, temp(11, 1, 1, Arch::X64), Address);
    Load.Addr = 0x9808;
    Func.Blocks[0].Ops.push_back(Load);
    if (Mode == AlsoAlone) {
      MedOp Alone = unary(NdOp::LOAD, temp(12, 1, 8, Arch::X64), Param);
      Alone.Addr = 0x980C;
      Func.Blocks[0].Ops.push_back(Alone);
    }
    inferMedTypes(Func, Arch::X64);
    ASSERT_EQ(Func.TypedParams.size(), 1u);
    const bool Pointer = Number || Mode == AlsoAlone || Mode == ToAnotherValue;
    EXPECT_EQ(Func.TypedParams[0].Type->Kind,
              Pointer ? NdTypeKind::Ptr : NdTypeKind::Int);
    const std::set<int> Pointers = detectPtrParamIds(Func);
    EXPECT_EQ(Pointers.count(Param.Id), Pointer ? 1u : 0u);
    // The layers above ask for the index words themselves.
    EXPECT_EQ(llvm::count(x86AddressIndexValues(Func), Param), Pointer ? 0 : 1);
  }
}

TEST(MedToHighCallArgs, Win64LateEighthStackArgKeepsCurrentFrameOnly) {
  constexpr va_t Callee = 0x140002000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;

  for (int Mode : {0, 1, 2}) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x140001000;
    Func.Name = "late_stack_arg";
    Func.CC = CallingConv::Win64;
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    const MedVar Rsp0 = reg(4, 0, 8, x86reg::RSP, Arch::X64);
    const MedVar Rsp1 = reg(4, 1, 8, x86reg::RSP, Arch::X64);
    const MedVar Rsp2 = reg(4, 2, 8, x86reg::RSP, Arch::X64);
    const MedVar Rsp3 = reg(4, 3, 8, x86reg::RSP, Arch::X64);
    int NextTemp = 100;
    auto stackStore = [&](const MedVar &Base, uint64_t Offset, uint64_t Value) {
      const MedVar Address = temp(NextTemp++, 1, 8, Arch::X64);
      Block.Ops.push_back(
          binary(NdOp::INT_ADD, Address, Base, MedVar::makeConst(Offset, 8)));
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(Address);
      Store.addInput(MedVar::makeConst(Value, 8));
      Block.Ops.push_back(std::move(Store));
    };

    // This write is relative to the entry SP, not the call's outgoing frame.
    // A scan widened without an SP basis boundary would invent a ninth arg.
    if (Mode == 1)
      stackStore(Rsp0, 0x40, 99);
    Block.Ops.push_back(
        binary(NdOp::INT_SUB, Rsp1, Rsp0, MedVar::makeConst(0x80, 8)));
    if (Mode == 2) {
      // A later COPY restores the entry SP, so this store belongs to the
      // abandoned frame even though its offset looks like a ninth arg.
      stackStore(Rsp1, 0x40, 99);
      Block.Ops.push_back(unary(NdOp::COPY, Rsp2, Rsp0));
    }
    const MedVar ActiveSp = Mode == 2 ? Rsp2 : Rsp1;
    const MedVar RenamedSp = Mode == 2 ? Rsp3 : Rsp2;
    stackStore(ActiveSp, 0x38, 0); // The eighth arg is set up first.
    // This SSA rename preserves the stack base; it must not stop the scan.
    Block.Ops.push_back(unary(NdOp::COPY, RenamedSp, ActiveSp));
    for (int I = 0; I < 9; ++I)
      Block.Ops.push_back(unary(NdOp::COPY, temp(NextTemp++, 1, 8, Arch::X64),
                                MedVar::makeConst(100 + I, 8)));
    stackStore(RenamedSp, 0x30, 7);
    stackStore(RenamedSp, 0x28, 6);
    stackStore(RenamedSp, 0x20, 5);
    for (const auto &[Id, Off, Value] :
         {std::tuple{10, x86reg::RCX, 1u}, std::tuple{11, x86reg::RDX, 2u},
          std::tuple{12, x86reg::R8, 3u}, std::tuple{13, x86reg::R9, 4u}})
      Block.Ops.push_back(unary(NdOp::COPY, reg(Id, 1, 8, Off, Arch::X64),
                                MedVar::makeConst(Value, 8)));
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = 0x140001080;
    Call.addInput(MedVar::makeConst(Callee, 8));
    Block.Ops.push_back(std::move(Call));
    Block.EndAddr = 0x140001088;
    Func.Blocks.push_back(std::move(Block));

    std::map<va_t, std::string> Names{{Callee, "eight_args"}};
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Image);
    Converter.setFuncNames(&Names);
    HighFunc High = Converter.convert(Func, Arch::X64);
    const HighExpr *FoundCall = nullptr;
    walkStmts(High.Body, [&](const HighStmt &Stmt) {
      forEachExpr(Stmt, [&](const ExprPtr &Expr) {
        auto Visit = [&](auto &&Self, const HighExpr *Node) -> void {
          if (!Node)
            return;
          if (Node->Kind == ExprKind::Call && Node->CallAddr == Callee)
            FoundCall = Node;
          Node->forEachChildExpr(
              [&](const ExprPtr &Child) { Self(Self, Child.get()); });
        };
        Visit(Visit, Expr.get());
      });
    });
    ASSERT_NE(FoundCall, nullptr);
    ASSERT_EQ(FoundCall->Operands.size(), 8u);
    ASSERT_EQ(FoundCall->Operands[7]->Kind, ExprKind::Const);
    EXPECT_EQ(FoundCall->Operands[7]->ConstVal, 0u);
  }
}

} // namespace

TEST(LowToMedX64CallingConv, ByteWriteRebuildIsNotAParameter) {
  // `mov r8b, 0Dh` lifts as a byte copy plus a rebuild of R8 from its old
  // upper bytes.  Only R8B is then used, so no incoming byte reaches a use
  // and R8 is not a parameter (HalpTimerInitializeClock).  When the full
  // rebuilt R8 is returned, its incoming upper bytes are used and it is.
  auto Convert = [](bool UseFullRegister) {
    LowFunc Low;
    Low.Entry = 0x140001000;
    Low.Name = "byte_rebuild";
    Low.Blocks.resize(1);
    LowBlock &Block = Low.Blocks[0];
    Block.Id = 0;
    Block.StartAddr = 0x140001000;
    Block.EndAddr = 0x140001010;
    auto Push = [&](NdOp Opcode, NdVar Out, std::initializer_list<NdVar> In) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Addr = 0x140001000;
      Op.Output = Out;
      for (const NdVar &V : In)
        Op.addInput(V);
      Block.Ops.push_back(Op);
    };
    const NdVar R8B = NdVar::reg(x86reg::R8, 1);
    const NdVar R8 = NdVar::reg(x86reg::R8, 8);
    const NdVar RAX = NdVar::reg(x86reg::RAX, 8);
    Push(NdOp::COPY, R8B, {NdVar::cst(0x0d, 1)});
    Push(NdOp::SUBBYTES, NdVar::tmp(1, 7), {R8, NdVar::cst(1, 8)});
    Push(NdOp::CONCAT, NdVar::tmp(2, 8), {NdVar::tmp(1, 7), R8B});
    Push(NdOp::COPY, R8, {NdVar::tmp(2, 8)});
    if (UseFullRegister)
      Push(NdOp::COPY, RAX, {R8});
    else
      Push(NdOp::INT_ZEXT, RAX, {R8B});
    LowOp Ret;
    Ret.Opcode = NdOp::RETURN;
    Ret.Addr = 0x14000100c;
    Ret.addInput(RAX);
    Block.Ops.push_back(Ret);
    return LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF);
  };
  const MedFunc ByteOnly = Convert(false);
  for (const MedVar &P : ByteOnly.Params)
    EXPECT_NE(P.RegOff, x86reg::R8) << ByteOnly.Params.size();
  const MedFunc Full = Convert(true);
  bool HasR8 = false;
  for (const MedVar &P : Full.Params)
    HasR8 |= P.RegOff == x86reg::R8;
  EXPECT_TRUE(HasR8) << Full.Params.size();
}

namespace {

/// One-block LowIR function whose ops \p Build appends at \p Entry.
template <typename BuildFn>
LowFunc makeOneBlockLow(va_t Entry, const char *Name, BuildFn Build) {
  LowFunc Low;
  Low.Entry = Entry;
  Low.Name = Name;
  Low.Blocks.resize(1);
  LowBlock &Block = Low.Blocks[0];
  Block.Id = 0;
  Block.StartAddr = Entry;
  Block.EndAddr = Entry + 0x10;
  auto Push = [&](NdOp Opcode, NdVar Out, std::initializer_list<NdVar> In) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Addr = Entry;
    Op.Output = Out;
    for (const NdVar &V : In)
      Op.addInput(V);
    Block.Ops.push_back(Op);
  };
  Build(Push);
  LowOp Ret;
  Ret.Opcode = NdOp::RETURN;
  Ret.Addr = Entry + 0xc;
  Block.Ops.push_back(Ret);
  return Low;
}

bool hasParameterIn(const MedFunc &Med, uint64_t RegOff) {
  return std::any_of(Med.Params.begin(), Med.Params.end(),
                     [&](const MedVar &P) { return P.RegOff == RegOff; });
}

} // namespace

TEST(LowToMedX86CallingConv,
     NonstandardIntegerInputsKeepTheirOwnRegisterOrder) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(int(Format));
    const NdVar ESI = NdVar::reg(x86reg::RSI, 4);
    const NdVar EDI = NdVar::reg(x86reg::RDI, 4);
    const NdVar EAX = NdVar::reg(x86reg::RAX, 4);
    LowFunc Low = makeOneBlockLow(0x1000, "custom_inputs", [&](auto Push) {
      Push(NdOp::LOAD, NdVar::tmp(1, 4), {ESI});
      Push(NdOp::LOAD, NdVar::tmp(2, 4), {EDI});
      Push(NdOp::INT_ADD, EAX, {NdVar::tmp(1, 4), NdVar::tmp(2, 4)});
    });
    Low.Blocks.front().Ops.back().addInput(EAX);
    const MedFunc Med = LowToMedConverter().convert(Low, Arch::X86, Format);
    ASSERT_EQ(Med.Params.size(), 2u);
    EXPECT_EQ(Med.IntegerArgumentRegisters,
              (std::vector<uint64_t>{x86reg::RSI, x86reg::RDI}));
    EXPECT_EQ(Med.Params[0].RegOff, x86reg::RSI);
    EXPECT_EQ(Med.Params[1].RegOff, x86reg::RDI);
    for (const auto &P : Med.Params)
      EXPECT_EQ(P.Size, 4u);
  }
}

TEST(LowToMedX86CallingConv, NonstandardInputsExcludePreservationAndDeadLanes) {
  for (uint64_t Register : {x86reg::RBX, x86reg::RSI, x86reg::RDI})
    for (bool Consume : {false, true}) {
      SCOPED_TRACE(testing::Message() << Register << ':' << Consume);
      const NdVar Input = NdVar::reg(Register, 4);
      const NdVar ESP = NdVar::reg(x86reg::RSP, 4);
      const NdVar EAX = NdVar::reg(x86reg::RAX, 4);
      LowFunc Low = makeOneBlockLow(0x1000, "saved_or_input", [&](auto Push) {
        Push(NdOp::INT_SUB, ESP, {ESP, NdVar::cst(8, 4)});
        Push(NdOp::INT_ADD, NdVar::tmp(1, 4), {ESP, NdVar::cst(4, 4)});
        Push(NdOp::STORE, NdVar(), {NdVar::tmp(1, 4), Input});
        Push(NdOp::INT_AND, NdVar::tmp(2, 4),
             {Input, NdVar::cst(0xffffff00u, 4)});
        Push(NdOp::INT_OR, Input, {NdVar::tmp(2, 4), NdVar::cst(7, 4)});
        if (Consume)
          Push(NdOp::COPY, EAX, {Input});
        else
          Push(NdOp::INT_AND, EAX, {Input, NdVar::cst(0xff, 4)});
        Push(NdOp::LOAD, Input, {NdVar::tmp(1, 4)});
        Push(NdOp::INT_ADD, ESP, {ESP, NdVar::cst(8, 4)});
      });
      Low.Blocks.front().Ops.back().addInput(EAX);
      const MedFunc Med =
          LowToMedConverter().convert(Low, Arch::X86, BinaryFormat::COFF);
      EXPECT_EQ(hasParameterIn(Med, Register), Consume);
      EXPECT_EQ(Med.Params.size(), Consume ? 1u : 0u);
    }
}

TEST(LowToMedX86CallingConv, AWriteOfTheRegisterEndsWhatAPartialOneKept) {
  // `mov ecx, [rdi]; jz 1f; and ch, 0xe3; or ecx, esi`: the last instruction
  // reads the bytes of ECX beside CH and writes all of RCX. The write of CH is
  // read as part of ECX there and nowhere as part of RCX, so nothing takes the
  // upper six bytes of RCX.
  const NdVar CH = NdVar::reg(x86reg::RCX + 1, 1);
  const NdVar ECX = NdVar::reg(x86reg::RCX, 4);
  const NdVar RAX = NdVar::reg(x86reg::RAX, 8);
  LowFunc Low = makeOneBlockLow(0x1000, "flags", [&](auto Push) {
    Push(NdOp::COPY, RAX, {NdVar::cst(0, 8)});
    Push(NdOp::LOAD, ECX, {NdVar::reg(x86reg::RDI, 8)});
  });
  LowOp &Branch = Low.Blocks.front().Ops.back();
  Branch.Opcode = NdOp::COND_BR;
  Branch.addInput(NdVar::cst(0x1200, 8));
  Branch.addInput(NdVar::reg(x86reg::ZF, 1));
  const LowFunc Rest = makeOneBlockLow(0x1100, "flags", [&](auto Push) {
    Push(NdOp::INT_AND, CH, {CH, NdVar::cst(0xe3, 1)});
    Push(NdOp::INT_OR, ECX, {ECX, NdVar::reg(x86reg::RSI, 4)});
    Push(NdOp::COPY, NdVar::reg(x86reg::RAX, 4), {ECX});
  });
  const LowFunc End = makeOneBlockLow(0x1200, "flags", [](auto) {});
  for (const LowFunc *Part : {&Rest, &End}) {
    LowBlock &Block = Low.Blocks.emplace_back(Part->Blocks.front());
    Block.Id = static_cast<int>(Low.Blocks.size()) - 1;
    Block.Preds = {0};
    Block.Ops.back().addInput(RAX);
    Low.Blocks.front().Succs.push_back(Block.Id);
  }
  const MedFunc Med =
      LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::ELF);
  bool Joins = false;
  for (const MedBlock &Block : Med.Blocks)
    for (const MedOp &Op : Block.Ops) {
      Joins |= Op.Opcode == NdOp::CONCAT && Op.Output.Size == 4;
      EXPECT_NE(Op.Output.Size, 6u);
    }
  EXPECT_TRUE(Joins);
}

TEST(LowToMedX86CallingConv, ScalarSSEMergeIsNotAParameterUntilALaneIsRead) {
  // `cvtsi2ss xmm2, eax; movss [esp+4], xmm2` keeps xmm2's upper lanes, so
  // its incoming value flows on there unread.  A phantom XMM parameter would
  // shift every i386 stack argument, so xmm2 is not one -- until a consumer
  // reads one of those incoming lanes.
  auto Convert = [](bool ReadUpperLane) {
    const NdVar ESP = NdVar::reg(x86reg::RSP, 4);
    const NdVar XMM2 = NdVar::reg(x86reg::XMM2, 16);
    LowFunc Low = makeOneBlockLow(0x1000, "sse_merge", [&](auto Push) {
      Push(NdOp::INT_ADD, NdVar::tmp(1, 4), {ESP, NdVar::cst(4, 4)});
      Push(NdOp::LOAD, NdVar::tmp(2, 4), {NdVar::tmp(1, 4)});
      Push(NdOp::FLOAT_INT2FLOAT, NdVar::tmp(3, 4), {NdVar::tmp(2, 4)});
      Push(NdOp::SUBBYTES, NdVar::tmp(4, 12), {XMM2, NdVar::cst(4, 4)});
      Push(NdOp::CONCAT, XMM2, {NdVar::tmp(4, 12), NdVar::tmp(3, 4)});
      Push(NdOp::SUBBYTES, NdVar::tmp(5, 4), {XMM2, NdVar::cst(0, 4)});
      Push(NdOp::STORE, NdVar(), {NdVar::tmp(1, 4), NdVar::tmp(5, 4)});
      if (ReadUpperLane) {
        Push(NdOp::SUBBYTES, NdVar::tmp(6, 4), {XMM2, NdVar::cst(4, 4)});
        Push(NdOp::STORE, NdVar(), {NdVar::tmp(1, 4), NdVar::tmp(6, 4)});
      }
    });
    return LowToMedConverter().convert(Low, Arch::X86);
  };
  const MedFunc Merged = Convert(false);
  EXPECT_FALSE(hasParameterIn(Merged, x86reg::XMM2));
  EXPECT_TRUE(hasParameterIn(Merged, kNoParamReg));
  EXPECT_TRUE(hasParameterIn(Convert(true), x86reg::XMM2));
}

TEST(LowToMedCallingConv, TheLowHalfOfAWiderReadIsWhatTheCodeWroteThere) {
  // `movq xmm0, rdx` leaves the upper half of YMM0 alone, and in a later block
  // `vinsertf128 ymm0, ymm0, xmm0, 1` reads the low half through the whole
  // register: the code's own value.  Only a read of the upper half asks for
  // what the caller left there.
  for (const bool Upper : {false, true}) {
    SCOPED_TRACE(Upper);
    const NdVar Pointer = NdVar::reg(x86reg::RCX, 8);
    const NdVar Value = NdVar::reg(x86reg::RDX, 8);
    const NdVar Xmm0 = NdVar::reg(x86reg::VectorBase, 16);
    const NdVar Ymm0 = NdVar::reg(x86reg::VectorBase, 32);
    LowFunc Low = makeOneBlockLow(0x1000, "splat", [&](auto Push) {
      Push(NdOp::INT_ZEXT, Xmm0, {Value});
      Push(NdOp::INT_EQUAL, NdVar::tmp(1, 1), {Value, NdVar::cst(0, 8)});
      Push(NdOp::COND_BR, NdVar(), {NdVar::cst(0x1020, 8), NdVar::tmp(1, 1)});
    });
    LowBlock &Head = Low.Blocks.front();
    LowOp Return = Head.Ops.back();
    Return.addInput(NdVar::reg(x86reg::RAX, 8));
    Head.Ops.pop_back();
    Head.Succs = {1, 2};
    LowFunc Reader = makeOneBlockLow(0x1010, "splat", [&](auto Push) {
      Push(NdOp::SUBBYTES, NdVar::tmp(1, 16),
           {Ymm0, NdVar::cst(Upper ? 16 : 0, 4)});
      Push(NdOp::STORE, NdVar(), {Pointer, NdVar::tmp(1, 16)});
    });
    Reader.Blocks.front().Ops.back() = Return;
    LowBlock Leaves;
    Leaves.StartAddr = 0x1020;
    Leaves.EndAddr = 0x1030;
    Leaves.Ops = {Return};
    Low.Blocks.push_back(Reader.Blocks.front());
    Low.Blocks.push_back(Leaves);
    for (int I = 1; I < 3; ++I) {
      Low.Blocks[I].Id = I;
      Low.Blocks[I].Preds = {0};
    }
    const MedFunc Med =
        LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(hasParameterIn(Med, x86reg::VectorBase), Upper);
    EXPECT_TRUE(hasParameterIn(Med, x86reg::RDX));
  }
}

TEST(LowToMedCallingConv, AScalarAboveNothingReadIsOneInEveryWidth) {
  // `movss xmm1, xmm0` keeps what the caller left above the scalar, in XMM1
  // and in the wider register, which another way through the code writes with
  // AVX.  A return in XMM0 or RAX reads neither.
  for (const bool Stored : {false, true}) {
    SCOPED_TRACE(Stored);
    const NdVar Pointer = NdVar::reg(x86reg::RCX, 8);
    const NdVar Value = NdVar::reg(x86reg::RDX, 8);
    const NdVar Xmm0 = NdVar::reg(x86reg::vectorReg(0), 16);
    const NdVar Xmm1 = NdVar::reg(x86reg::vectorReg(1), 16);
    const NdVar Zmm1 = NdVar::reg(x86reg::vectorReg(1), 64);
    LowFunc Low = makeOneBlockLow(0x1000, "leftover", [&](auto Push) {
      Push(NdOp::INT_EQUAL, NdVar::tmp(1, 1), {Value, NdVar::cst(0, 8)});
      Push(NdOp::COND_BR, NdVar(), {NdVar::cst(0x1020, 8), NdVar::tmp(1, 1)});
    });
    LowBlock &Head = Low.Blocks.front();
    LowOp Return = Head.Ops.back();
    Return.addInput(NdVar::reg(x86reg::RAX, 8));
    Head.Ops.pop_back();
    Head.Succs = {1, 2};
    LowFunc Merges = makeOneBlockLow(0x1010, "leftover", [&](auto Push) {
      Push(NdOp::SUBBYTES, NdVar::tmp(1, 4), {Xmm0, NdVar::cst(0, 4)});
      Push(NdOp::SUBBYTES, NdVar::tmp(2, 12), {Xmm1, NdVar::cst(4, 4)});
      Push(NdOp::CONCAT, Xmm1, {NdVar::tmp(2, 12), NdVar::tmp(1, 4)});
      if (Stored)
        Push(NdOp::STORE, NdVar(), {Pointer, Xmm1});
    });
    Merges.Blocks.front().Ops.back() = Return;
    LowFunc Writes = makeOneBlockLow(0x1020, "leftover", [&](auto Push) {
      Push(NdOp::SUBBYTES, NdVar::tmp(1, 4), {Xmm0, NdVar::cst(0, 4)});
      Push(NdOp::INT_ZEXT, Zmm1, {NdVar::tmp(1, 4)});
    });
    Writes.Blocks.front().Ops.back() = Return;
    Low.Blocks.push_back(Merges.Blocks.front());
    Low.Blocks.push_back(Writes.Blocks.front());
    for (int I = 1; I < 3; ++I) {
      Low.Blocks[I].Id = I;
      Low.Blocks[I].Preds = {0};
    }
    const MedFunc Med =
        LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(hasParameterIn(Med, x86reg::vectorReg(1)), Stored);
  }
}

TEST(LowToMedCallingConv,
     LaneInsertIntoXMM0IsAParameterOnlyWhenItsLanesAreRead) {
  // A scalar write into an incoming xmm0 keeps its upper lanes.  i386
  // returns floating point in x87 st0 and records in memory, so the merge is
  // not returned.  x86-64 returns a scalar in the low lane, which the write
  // replaced: the kept lanes reach no result, and like `cvtsi2sd xmm0, edi`
  // of a `double f(int)` they make no parameter.  A read of the whole
  // register still observes them.
  auto Convert = [](Arch TheArch, bool StoreWhole) {
    const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
    const NdVar Pointer = NdVar::reg(
        TRI.IntParamRegs.empty() ? x86reg::RAX : TRI.IntParamRegs.front(),
        TRI.PointerSize);
    const NdVar XMM0 = NdVar::reg(x86reg::XMM0, 16);
    LowFunc Low = makeOneBlockLow(0x1000, "lane_insert", [&](auto Push) {
      Push(NdOp::LOAD, NdVar::tmp(1, 4), {Pointer});
      Push(NdOp::SUBBYTES, NdVar::tmp(2, 12), {XMM0, NdVar::cst(4, 4)});
      Push(NdOp::CONCAT, XMM0, {NdVar::tmp(2, 12), NdVar::tmp(1, 4)});
      if (StoreWhole)
        Push(NdOp::STORE, NdVar(), {Pointer, XMM0});
    });
    return LowToMedConverter().convert(Low, TheArch);
  };
  EXPECT_FALSE(hasParameterIn(Convert(Arch::X64, false), x86reg::XMM0));
  EXPECT_FALSE(hasParameterIn(Convert(Arch::X86, false), x86reg::XMM0));
  EXPECT_TRUE(hasParameterIn(Convert(Arch::X64, true), x86reg::XMM0));
}

TEST(LowToMedCallingConv, AMaskOverAnIncomingRegisterReadsItInEveryWidth) {
  // `return -x;` flips one bit of the incoming register and hands it back:
  // `xorpd xmm0, [rdi]` in place, `vxorpd` with the register then widened from
  // its own low bytes, as AArch64 widens every D register it writes.  A copy
  // of the register onto itself changes nothing.  After `cvtsi2sd xmm0, edi`
  // the same mask covers a value of the function's own, and only the lanes
  // the conversion kept come in.
  struct Case {
    Arch Architecture;
    bool Widens, CopiesItself, Converts;
  };
  for (const Case &C :
       {Case{Arch::X64, false, false, false},
        Case{Arch::X64, true, false, false}, Case{Arch::X64, true, true, false},
        Case{Arch::X64, false, false, true}, Case{Arch::X64, true, false, true},
        Case{Arch::AArch64, true, false, false},
        Case{Arch::AArch64, true, true, false}}) {
    SCOPED_TRACE(testing::Message() << getArchName(C.Architecture) << C.Widens
                                    << C.CopiesItself << C.Converts);
    const bool IsX64 = C.Architecture == Arch::X64;
    const uint64_t Register =
        IsX64 ? uint64_t(x86reg::XMM0) : uint64_t(a64reg::V0);
    const uint16_t Bytes = IsX64 ? 16 : 8, Wide = IsX64 ? 64 : 16;
    const NdVar Low = NdVar::reg(Register, Bytes);
    const NdVar Pointer =
        NdVar::reg(getTargetRegInfo(C.Architecture).IntParamRegs.front(), 8);
    const LowFunc Func = makeOneBlockLow(0x1000, "flip", [&](auto Push) {
      if (C.Converts) {
        Push(NdOp::FLOAT_INT2FLOAT, NdVar::tmp(1, 8),
             {NdVar::reg(x86reg::RDI, 4)});
        Push(NdOp::SUBBYTES, NdVar::tmp(2, 8), {Low, NdVar::cst(8, 4)});
        Push(NdOp::CONCAT, Low, {NdVar::tmp(2, 8), NdVar::tmp(1, 8)});
      }
      Push(NdOp::LOAD, NdVar::tmp(3, Bytes), {Pointer});
      Push(NdOp::INT_XOR, Low, {Low, NdVar::tmp(3, Bytes)});
      if (C.CopiesItself)
        Push(NdOp::COPY, Low, {Low});
      if (C.Widens)
        Push(NdOp::INT_ZEXT, NdVar::reg(Register, Wide), {Low});
    });
    EXPECT_EQ(hasParameterIn(LowToMedConverter().convert(Func, C.Architecture),
                             Register),
              !C.Converts);
  }
}

TEST(LowToMedCallingConv, AJoinIsJudgedByEachWayIntoIt) {
  // `if (n) return n;` in a `double f(long)` leaves XMM0 alone on one way out
  // and converts into it on the other, above the incoming lanes: neither way
  // returns anything that came in.  Where a third way moves an incoming
  // register there, that one is read.
  const NdVar XMM0 = NdVar::reg(x86reg::XMM0, 16);
  const NdVar XMM1 = NdVar::reg(x86reg::XMM1, 16);
  const NdVar RDI = NdVar::reg(x86reg::RDI, 8);
  enum class Third { None, Zero, Scaled, Second };
  const auto Convert = [&](Third Way) {
    LowFunc Low;
    Low.Entry = 0x1000;
    Low.Name = "joined";
    const int Ways = Way == Third::None ? 2 : 3;
    Low.Blocks.resize(Ways + 2);
    LowBlock &Join = Low.Blocks.back();
    for (int I = 0; I < Ways + 2; ++I) {
      Low.Blocks[I].Id = I;
      Low.Blocks[I].StartAddr = 0x1000 + 0x20 * I;
      Low.Blocks[I].EndAddr = Low.Blocks[I].StartAddr + 0x20;
    }
    const auto Push = [](LowBlock &Block, NdOp Opcode, NdVar Out,
                         std::initializer_list<NdVar> In) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Addr = Block.StartAddr + 4 * Block.Ops.size();
      Op.Output = Out;
      for (const NdVar &V : In)
        Op.addInput(V);
      Block.Ops.push_back(Op);
    };
    for (int I = 1; I <= Ways; ++I) {
      Low.Blocks[0].Succs.push_back(I);
      Low.Blocks[I].Preds = {0};
      Low.Blocks[I].Succs = {Ways + 1};
      Join.Preds.push_back(I);
    }
    LowBlock &Entry = Low.Blocks[0];
    Push(Entry, NdOp::INT_ADD, NdVar::tmp(9, 8), {RDI, NdVar::cst(8, 8)});
    Push(Entry, NdOp::INDIR_BR, NdVar(), {NdVar::tmp(9, 8)});
    // The first way changes nothing.
    LowBlock &Converts = Low.Blocks[2];
    Push(Converts, NdOp::FLOAT_INT2FLOAT, NdVar::tmp(1, 8), {RDI});
    Push(Converts, NdOp::SUBBYTES, NdVar::tmp(2, 8), {XMM0, NdVar::cst(8, 4)});
    Push(Converts, NdOp::CONCAT, XMM0, {NdVar::tmp(2, 8), NdVar::tmp(1, 8)});
    LowBlock &Last = Low.Blocks[Ways];
    if (Way == Third::Zero)
      Push(Last, NdOp::INT_XOR, XMM0, {XMM0, XMM0});
    if (Way == Third::Scaled) {
      Push(Last, NdOp::SUBBYTES, NdVar::tmp(3, 8), {XMM0, NdVar::cst(0, 4)});
      Push(Last, NdOp::FLOAT_ADD, NdVar::tmp(4, 8),
           {NdVar::tmp(3, 8), NdVar::tmp(3, 8)});
      Push(Last, NdOp::INT_ZEXT, XMM0, {NdVar::tmp(4, 8)});
    }
    if (Way == Third::Second)
      Push(Last, NdOp::COPY, XMM0, {XMM1});
    Push(Join, NdOp::RETURN, NdVar(), {NdVar::reg(x86reg::RAX, 8)});
    return LowToMedConverter().convert(Low, Arch::X64);
  };
  for (const Third Way : {Third::None, Third::Zero}) {
    const MedFunc Med = Convert(Way);
    EXPECT_FALSE(hasParameterIn(Med, x86reg::XMM0));
    EXPECT_TRUE(hasParameterIn(Med, x86reg::RDI));
  }
  EXPECT_TRUE(hasParameterIn(Convert(Third::Scaled), x86reg::XMM0));
  EXPECT_TRUE(hasParameterIn(Convert(Third::Second), x86reg::XMM1));
}

TEST(LowToMedX86CallingConv, AScalarReadOfAnXMMArgumentIsAFloatOrDouble) {
  // `mulsd xmm0, xmm1` of `double f(double a, double b)` reads only each
  // register's low eight bytes: both are double parameters.  `cvtsi2sd xmm1,
  // edi` first makes xmm1 a scratch merge, which is no parameter at all.
  auto Convert = [](bool XMM1IsScratch, bool ReadWholeXMM0) {
    const NdVar XMM0 = NdVar::reg(x86reg::XMM0, 16);
    const NdVar XMM1 = NdVar::reg(x86reg::XMM1, 16);
    const NdVar RDI = NdVar::reg(x86reg::RDI, 8);
    LowFunc Low = makeOneBlockLow(0x1000, "mul", [&](auto Push) {
      if (XMM1IsScratch) {
        Push(NdOp::FLOAT_INT2FLOAT, NdVar::tmp(1, 8),
             {NdVar::reg(x86reg::RDI, 4)});
        Push(NdOp::SUBBYTES, NdVar::tmp(2, 8), {XMM1, NdVar::cst(8, 4)});
        Push(NdOp::CONCAT, XMM1, {NdVar::tmp(2, 8), NdVar::tmp(1, 8)});
      }
      Push(NdOp::SUBBYTES, NdVar::tmp(3, 8), {XMM0, NdVar::cst(0, 4)});
      Push(NdOp::SUBBYTES, NdVar::tmp(4, 8), {XMM1, NdVar::cst(0, 4)});
      Push(NdOp::FLOAT_MULT, NdVar::tmp(5, 8),
           {NdVar::tmp(3, 8), NdVar::tmp(4, 8)});
      if (ReadWholeXMM0)
        Push(NdOp::STORE, NdVar(), {RDI, XMM0});
      Push(NdOp::SUBBYTES, NdVar::tmp(6, 8), {XMM0, NdVar::cst(8, 4)});
      Push(NdOp::CONCAT, XMM0, {NdVar::tmp(6, 8), NdVar::tmp(5, 8)});
    });
    return LowToMedConverter().convert(Low, Arch::X64);
  };
  const MedFunc Both = Convert(false, false);
  ASSERT_TRUE(hasParameterIn(Both, x86reg::XMM0));
  ASSERT_TRUE(hasParameterIn(Both, x86reg::XMM1));
  EXPECT_EQ(Both.FPParamScalarBytes.count(x86reg::XMM0), 1u);
  EXPECT_EQ(Both.FPParamScalarBytes.at(x86reg::XMM0), 8u);
  EXPECT_EQ(Both.FPParamScalarBytes.at(x86reg::XMM1), 8u);

  const MedFunc Mixed = Convert(true, false);
  EXPECT_TRUE(hasParameterIn(Mixed, x86reg::XMM0));
  EXPECT_FALSE(hasParameterIn(Mixed, x86reg::XMM1));

  // A whole-register store reads the upper lane too: a vector.
  const MedFunc Whole = Convert(false, true);
  EXPECT_TRUE(hasParameterIn(Whole, x86reg::XMM0));
  EXPECT_EQ(Whole.FPParamScalarBytes.count(x86reg::XMM0), 0u);
}

TEST(CallRegisterEffects, PartialWriteSatisfiesNarrowerRead) {
  // `mov dl, r8b; ...; neg dl` reads DL only after writing it: DL is not an
  // argument. `mov cl, r8b; ...; mov eax, ecx` still reads the upper ECX.
  auto Family = [](uint64_t RegOff) { return RegOff / 8; };
  RegisterStep WriteDL;
  WriteDL.Reads[Family(x86reg::R8)] = 1;
  WriteDL.LowWrites[Family(x86reg::RDX)] = 1;
  RegisterStep ReadDL;
  ReadDL.Reads[Family(x86reg::RDX)] = 1;
  RegisterStep WriteCL;
  WriteCL.LowWrites[Family(x86reg::RCX)] = 1;
  RegisterStep ReadECX;
  ReadECX.Reads[Family(x86reg::RCX)] = 4;
  LocalRegisterEffect Effect;
  Effect.Blocks.push_back({{WriteDL, ReadDL, WriteCL, ReadECX}, {}});
  const va_t Entry = 0x140001000;
  const GPRFamilyMask Args =
      (1u << Family(x86reg::RCX)) | (1u << Family(x86reg::RDX)) |
      (1u << Family(x86reg::R8)) | (1u << Family(x86reg::R9));
  const auto Summaries =
      solveCallRegisterEffects({{Entry, Effect}}, Args, Args);
  ASSERT_TRUE(Summaries.EntryReads.count(Entry));
  const GPRReadWidths &Reads = Summaries.EntryReads.at(Entry);
  EXPECT_EQ(Reads[Family(x86reg::RDX)], 0u);
  EXPECT_EQ(Reads[Family(x86reg::RCX)], 4u);
  EXPECT_EQ(Reads[Family(x86reg::R8)], 1u);
}

TEST(CallRegisterEffects, ExitConstantsRequireAgreementAtEveryReturn) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  for (unsigned Case = 0; Case != 5; ++Case) {
    SCOPED_TRACE(Case);
    LowFunc Function = makeOneBlockLow(0x1000, "exits", [&](auto Push) {
      Push(NdOp::COPY, RCX, {NdVar::cst(27, 8)});
    });
    LowBlock First = Function.Blocks.front();
    First.Id = 1;
    First.StartAddr = 0x1100;
    LowBlock Second = First;
    Second.Id = 2;
    Second.StartAddr = 0x1200;
    if (Case == 1)
      Second.Ops.front().Inputs[0] = NdVar::cst(28, 8);
    if (Case == 2)
      Second.Ops.erase(Second.Ops.begin());
    if (Case == 3) {
      Second.Ops.front().Output.Size = 1;
      Second.Ops.front().Inputs[0].Size = 1;
    }
    LowBlock Entry;
    Entry.Id = 0;
    Entry.StartAddr = Function.Entry;
    Entry.Succs = {1, 2};
    LowOp Branch;
    Branch.Opcode = NdOp::COND_BR;
    Branch.addInput(NdVar::cst(First.StartAddr, 8));
    Branch.addInput(NdVar::reg(x86reg::ZF, 1));
    Entry.Ops.push_back(Branch);
    Function.Blocks = {Entry, First, Second};
    if (Case == 4)
      std::swap(Function.Blocks[1], Function.Blocks[2]);
    const auto Effect = localRegisterEffect(Image, Function);
    const GPRExitConstants Expected = Case == 0 || Case == 4
                                          ? GPRExitConstants{{x86reg::RCX, 27}}
                                          : GPRExitConstants{};
    EXPECT_EQ(Effect.ExitConstants, Expected);
    const auto Summaries =
        solveCallRegisterEffects({{Function.Entry, Effect}}, 0, 0);
    if (Expected.empty())
      EXPECT_FALSE(Summaries.ExitConstants.count(Function.Entry));
    else
      EXPECT_EQ(Summaries.ExitConstants.at(Function.Entry), Expected);
  }
}

TEST(CallRegisterEffects, ScalarLeafRetentionSkipsOrdinaryResults) {
  for (auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Shape : {0u, 1u, 3u}) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(Shape);
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Format = Format;
      Segment Text;
      Text.VA = 0x1000;
      Text.Size = 16;
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Text.Data.resize(16, 0x90);
      Text.Data[12] = 0xC3;
      Image.Segments.push_back(std::move(Text));
      const auto RAX = NdVar::reg(x86reg::RAX, 8);
      const auto RCX = NdVar::reg(x86reg::RCX, 8);
      auto Function = makeOneBlockLow(0x1000, "leaf", [&](auto Push) {
        Push(NdOp::COPY, RAX, {RCX});
        if (Shape)
          Push(NdOp::COPY, NdVar::reg(Shape == 3 ? x86reg::RBX : x86reg::R8, 8),
               {Shape == 1 ? NdVar::cst(27, 8) : RCX});
      });
      Function.Blocks.front().Ops.back().addInput(RAX);
      const auto Effect = localRegisterEffect(Image, Function);
      EXPECT_FALSE(Effect.RegisterLeaf);
      if (Shape == 1)
        EXPECT_EQ(Effect.ExitConstants, (GPRExitConstants{{x86reg::R8, 27}}));
    }
}

TEST(CallRegisterEffects, StatusFlagsDoNotSurviveOrdinaryCalls) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Indirect : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(Target));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(Indirect);
        const auto &Registers = getTargetRegInfo(Target);
        const auto Flag = NdVar::reg(Registers.FlagCF, 1);
        const auto Result =
            NdVar::reg(Registers.IntReturnReg, Registers.PointerSize);
        auto Low = makeOneBlockLow(0x1000, "flags", [&](auto Push) {
          Push(NdOp::COPY, Flag, {NdVar::cst(1, 1)});
          Push(Indirect ? NdOp::INDIR_CALL : NdOp::CALL, {},
               {NdVar::cst(0x2000, Registers.PointerSize)});
          Push(NdOp::INT_ZEXT, Result, {Flag});
        });
        Low.Blocks.front().Ops.back().addInput(Result);
        LowToMedConverter Converter;
        const auto Med = Converter.convert(Low, Target, Format);
        const MedCallClobber *FlagResult = nullptr;
        for (const auto &Clobber : Med.CallClobbers)
          if (Clobber.Value.Kind == MedVar::Flag &&
              Clobber.Value.RegOff == Registers.FlagCF)
            FlagResult = &Clobber;
        ASSERT_NE(FlagResult, nullptr);
        bool ReadsResult = false;
        for (const auto &Block : Med.Blocks)
          for (const auto &Op : Block.Ops)
            for (unsigned I = 0; I < Op.NumInputs; ++I)
              ReadsResult |= Op.Inputs[I] == FlagResult->Value;
        EXPECT_TRUE(ReadsResult);
        EXPECT_TRUE(verifyMedFunc(Med, "status-flag-call"));
        if (Target == Arch::X64 && Format == BinaryFormat::COFF && !Indirect)
          for (bool Wide : {false, true}) {
            auto Malformed = Med;
            for (auto &Clobber : Malformed.CallClobbers)
              if (Clobber.Value.Kind == MedVar::Flag) {
                if (Wide)
                  Clobber.Value.Size = 2;
                else
                  Clobber.Value.RegOff = Registers.IntReturnReg;
              }
            EXPECT_FALSE(verifyMedFunc(Malformed, "malformed-flag-call"));
          }
      }
}

TEST(CallRegisterEffects, ExitConstantsKeepUnknownAndAddressBoundaries) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  for (unsigned Case = 0; Case != 9; ++Case) {
    SCOPED_TRACE(Case);
    LowFunc Function = makeOneBlockLow(0x1000, "opaque", [&](auto Push) {
      auto Constant = NdVar::cst(27, 8);
      if (Case == 0)
        Constant.Provenance = ConstantAddressProvenance::CodeAddress;
      Push(NdOp::COPY, RCX, {Constant});
      if (Case == 1)
        Push(NdOp::CALL, NdVar::reg(x86reg::RAX, 8), {NdVar::cst(0x2000, 8)});
      if (Case == 2)
        Push(NdOp::LOAD, RCX, {NdVar::reg(x86reg::RDX, 8)});
      if (Case == 3)
        Push(NdOp::COPY, RCX, {NdVar::reg(x86reg::RDX, 8)});
      if (Case == 4)
        Push(NdOp::COPY, NdVar::reg(x86reg::RCX + 1, 1),
             {NdVar::reg(x86reg::RDX, 1)});
      if (Case == 5)
        Push(NdOp::INTRINSIC, {}, {});
    });
    if (Case == 6)
      Function.Blocks.front().ExceptionalSuccs.push_back({-1, 0});
    if (Case == 7)
      Function.ModuleAnalysisRoots.insert(0x1001);
    if (Case == 8)
      Function.UnsafeIndirectBranchAddresses.insert(0x1001);
    EXPECT_TRUE(localRegisterEffect(Image, Function).ExitConstants.empty());
  }
}

TEST(CallRegisterEffects, ExitConstantsFollowUniquePredecessors) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  for (unsigned Case = 0; Case != 10; ++Case) {
    SCOPED_TRACE(Case);
    LowFunc Function = makeOneBlockLow(0x1000, "split_exits", [&](auto Push) {
      Push(NdOp::COPY, RCX, {NdVar::cst(27, 8)});
    });
    LowBlock First;
    First.Id = 1;
    First.StartAddr = 0x1100;
    First.EndAddr = 0x1101;
    First.Preds = {0};
    First.Ops = {Function.Blocks.front().Ops.back()};
    LowBlock Second = First;
    Second.Id = 2;
    Second.StartAddr = 0x1200;
    Second.EndAddr = 0x1201;
    auto &Entry = Function.Blocks.front();
    Entry.Succs = {1, 2};
    auto &Branch = Entry.Ops.back();
    Branch.Opcode = NdOp::COND_BR;
    Branch.NumInputs = 0;
    Branch.addInput(NdVar::cst(First.StartAddr, 8));
    Branch.addInput(NdVar::reg(x86reg::ZF, 1));
    if (Case == 1 || Case == 2) {
      LowOp Write;
      Write.Opcode = NdOp::COPY;
      Write.Output = NdVar::reg(x86reg::RCX, Case == 1 ? 8 : 1);
      Write.addInput(NdVar::cst(28, Write.Output.Size));
      Second.Ops.insert(Second.Ops.begin(), Write);
    }
    if (Case == 3)
      Second.ExceptionalPreds.push_back({-1, 0});
    if (Case == 4)
      Function.OrdinaryModuleAnalysisRoots.insert(First.StartAddr);
    if (Case == 5)
      Entry.Ops.front().Inputs[0].Provenance =
          ConstantAddressProvenance::DataAddress;
    if (Case == 6) {
      // An ordinary fallthrough carries the same definition.
      Entry.Ops.pop_back();
      Entry.EndAddr = First.StartAddr;
      Entry.Succs = {1};
    }
    if (Case == 7) {
      // An inconsistent fallthrough is not a source-state proof.
      Entry.Ops.pop_back();
      Entry.EndAddr = First.StartAddr - 1;
      Entry.Succs = {1};
    }
    Function.Blocks.push_back(First);
    if (Case != 6 && Case != 7)
      Function.Blocks.push_back(Second);
    if (Case == 8)
      std::swap(Function.Blocks[1], Function.Blocks[2]);
    if (Case == 9) {
      // Both predecessors carry the same inherited value into the join.
      Function.Blocks[2].Succs = {1};
      Function.Blocks[1].Preds.push_back(2);
      auto &Jump = Function.Blocks[2].Ops.back();
      Jump.Opcode = NdOp::BRANCH;
      Jump.NumInputs = 0;
      Jump.addInput(NdVar::cst(First.StartAddr, 8));
    }
    const GPRExitConstants Expected = Case == 0 || Case == 6 || Case >= 8
                                          ? GPRExitConstants{{x86reg::RCX, 27}}
                                          : GPRExitConstants{};
    const auto Effect = localRegisterEffect(Image, Function);
    EXPECT_EQ(Effect.ExitConstants, Expected);
  }
}

TEST(CallRegisterEffects, ExitConstantsIntersectAllPredecessorsAtJoins) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  const auto RDX = NdVar::reg(x86reg::RDX, 8);
  for (unsigned Case = 0; Case != 13; ++Case) {
    SCOPED_TRACE(Case);
    LowFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "joined_exits";
    Function.Blocks.resize(4);
    auto Add = [&](size_t B, NdOp Opcode, NdVar Out,
                   std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Output = Out;
      Op.Addr = 0x1000 + B * 0x100 + Function.Blocks[B].Ops.size();
      for (auto Input : Inputs)
        Op.addInput(Input);
      Function.Blocks[B].Ops.push_back(Op);
    };
    for (size_t B = 0; B != Function.Blocks.size(); ++B) {
      Function.Blocks[B].Id = B;
      Function.Blocks[B].StartAddr = 0x1000 + B * 0x100;
      Function.Blocks[B].EndAddr = Function.Blocks[B].StartAddr + 0x10;
    }
    Function.Blocks[0].Succs = {1, 2};
    Add(0, NdOp::COND_BR, {},
        {NdVar::cst(0x1100, 8), NdVar::reg(x86reg::ZF, 1)});
    for (size_t B : {1u, 2u}) {
      Function.Blocks[B].Succs = {3};
      Add(B, NdOp::COPY, RCX, {NdVar::cst(27, 8)});
      Add(B, NdOp::BRANCH, {}, {NdVar::cst(0x1300, 8)});
    }
    Add(3, NdOp::INT_ADD, RCX, {RCX, NdVar::cst(1, 8)});
    Add(3, NdOp::RETURN, {}, {NdVar::reg(x86reg::RAX, 8)});
    if (Case == 1)
      Function.Blocks[2].Ops.front().Inputs[0] = NdVar::cst(28, 8);
    if (Case == 2)
      Function.Blocks[2].Ops.erase(Function.Blocks[2].Ops.begin());
    if (Case == 3) {
      auto &Write = Function.Blocks[2].Ops.front();
      Write.Output.Size = Write.Inputs[0].Size = 1;
    }
    if (Case == 4)
      Function.Blocks[2].Ops.front().Inputs[0] = RDX;
    if (Case == 5)
      Function.Blocks[2].Ops.front().Inputs[0].Provenance =
          ConstantAddressProvenance::DataAddress;
    if (Case == 6 || Case == 7) {
      // A second edge from one predecessor must still meet the other path.
      Function.Blocks[1].Succs.push_back(3);
      if (Case == 7)
        Function.Blocks[2].Ops.front().Inputs[0] = RDX;
    }
    if (Case == 8) {
      // Backedges cannot establish a value at the ordinary entry.
      Function.Blocks[2].Succs = {0};
      Function.Blocks[2].Ops.back().Inputs[0] = NdVar::cst(0x1000, 8);
      Function.Blocks[1].Ops.front().Inputs[0] = RDX;
    }
    if (Case == 9 || Case == 10) {
      // The loop's join keeps its existing conservative boundary. A local
      // definition at that boundary may still reach its unique exit child.
      Function.Blocks[1].Succs = {1, 3};
      Function.Blocks[1].Ops.back().Opcode = NdOp::COND_BR;
      Function.Blocks[1].Ops.back().addInput(NdVar::reg(x86reg::ZF, 1));
      Function.Blocks[2].Succs = {1};
      Function.Blocks[2].Ops.back().Inputs[0] = NdVar::cst(0x1100, 8);
      if (Case == 10)
        Function.Blocks[1].Ops.front().Inputs[0] = RDX;
    }
    if (Case == 11) {
      // An unreachable extra predecessor supplies no guessed entry state.
      LowBlock Extra = Function.Blocks[2];
      Extra.Id = 4;
      Extra.StartAddr = 0x1400;
      Extra.Ops.front().Inputs[0] = RDX;
      Function.Blocks.push_back(std::move(Extra));
    }
    if (Case == 12)
      Function.Blocks[3].Ops.front().Inputs[0] = NdVar::tmp(42, 8);
    const GPRExitConstants Expected = Case == 0 || Case == 6 || Case == 9
                                          ? GPRExitConstants{{x86reg::RCX, 28}}
                                          : GPRExitConstants{};
    // Entry is fixed, but block and successor order cannot choose the fact.
    for (unsigned Order = 0; Order != 4; ++Order) {
      SCOPED_TRACE(Order);
      EXPECT_EQ(localRegisterEffect(Image, Function).ExitConstants, Expected);
      std::reverse(Function.Blocks.begin() + 1, Function.Blocks.end());
      if (Order == 1)
        for (auto &Block : Function.Blocks)
          std::reverse(Block.Succs.begin(), Block.Succs.end());
    }
  }
}

TEST(CallRegisterEffects, ExitConstantsUseScalarWidthsAndBoundedWork) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  const auto ECX = NdVar::reg(x86reg::RCX, 4);
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  LowFunc Function = makeOneBlockLow(0x1000, "scalar", [&](auto Push) {
    Push(NdOp::COPY, ECX, {NdVar::cst(0xFFFFFFFE, 4)});
    Push(NdOp::INT_ADD, ECX, {ECX, NdVar::cst(3, 4)});
    Push(NdOp::INT_ZEXT, RCX, {ECX});
  });
  const GPRExitConstants Expected{{x86reg::RCX, 1}};
  EXPECT_EQ(localRegisterEffect(Image, Function).ExitConstants, Expected);
  auto &Ops = Function.Blocks.front().Ops;
  const LowOp Padding = Ops.front();
  Ops.insert(Ops.begin(), limits::kMaxCallExitConstantOps - Ops.size(),
             Padding);
  EXPECT_EQ(localRegisterEffect(Image, Function).ExitConstants, Expected);
  Ops.insert(Ops.begin(), Padding);
  EXPECT_TRUE(localRegisterEffect(Image, Function).ExitConstants.empty());
}

TEST(CallRegisterEffects, ExitConstantsCarryNestedJoinsWithinBodyBudget) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  LowFunc Function = makeOneBlockLow(0x1000, "diamonds", [&](auto Push) {
    Push(NdOp::COPY, RCX, {NdVar::cst(27, 8)});
  });
  constexpr size_t Diamonds = 64;
  for (size_t I = 0; I < Diamonds; ++I) {
    const size_t Head = Function.Blocks.size() - 1;
    const int Left = Function.Blocks.size(), Right = Left + 1, Join = Left + 2;
    auto Address = [](int Id) { return va_t(0x1000 + Id * 0x100); };
    auto &Before = Function.Blocks.back();
    Before.Succs = {Left, Right};
    auto &Conditional = Before.Ops.back();
    Conditional.Opcode = NdOp::COND_BR;
    Conditional.NumInputs = 0;
    Conditional.addInput(NdVar::cst(Address(Left), 8));
    Conditional.addInput(NdVar::reg(x86reg::ZF, 1));
    for (int Id : {Left, Right, Join}) {
      auto Local = makeOneBlockLow(Address(Id), "", [&](auto Push) {
        if (Id == Join)
          Push(NdOp::INT_ADD, RCX, {RCX, NdVar::cst(1, 8)});
      });
      auto Block = std::move(Local.Blocks.front());
      Block.Id = Id;
      if (Id != Join) {
        Block.Succs = {Join};
        Block.Preds = {static_cast<int>(Head)};
        Block.Ops.back().Opcode = NdOp::BRANCH;
        Block.Ops.back().addInput(NdVar::cst(Address(Join), 8));
      } else
        Block.Preds = {Left, Right};
      Function.Blocks.push_back(std::move(Block));
    }
  }
  const GPRExitConstants Expected{{x86reg::RCX, 27 + Diamonds}};
  EXPECT_EQ(localRegisterEffect(Image, Function).ExitConstants, Expected);
  std::reverse(Function.Blocks.begin() + 1, Function.Blocks.end());
  EXPECT_EQ(localRegisterEffect(Image, Function).ExitConstants, Expected);
  size_t Operations = 0;
  for (const auto &Block : Function.Blocks)
    Operations += Block.Ops.size();
  ASSERT_LT(Operations, limits::kMaxCallExitConstantOps);
  LowOp Padding;
  Padding.Opcode = NdOp::COPY;
  Padding.Output = NdVar::tmp(1, 8);
  Padding.addInput(NdVar::cst(0, 8));
  auto &Ops = Function.Blocks.front().Ops;
  Ops.insert(Ops.begin(), limits::kMaxCallExitConstantOps - Operations,
             Padding);
  EXPECT_EQ(localRegisterEffect(Image, Function).ExitConstants, Expected);
  Ops.insert(Ops.begin(), Padding);
  EXPECT_TRUE(localRegisterEffect(Image, Function).ExitConstants.empty());
}

TEST(CallRegisterEffects, ExitConstantsCarryRegistersButNotInstructionTemps) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  for (bool Temporary : {false, true}) {
    SCOPED_TRACE(Temporary);
    const auto Value = Temporary ? NdVar::tmp(0, 8) : RCX;
    LowFunc Function = makeOneBlockLow(0x1000, "chain", [&](auto Push) {
      Push(NdOp::COPY, Value, {NdVar::cst(27, 8)});
    });
    const LowOp Return = Function.Blocks.front().Ops.back();
    constexpr size_t Blocks = 64;
    for (size_t I = 0; I < Blocks; ++I) {
      if (I) {
        LowBlock Block;
        Block.Id = I;
        Block.StartAddr = Function.Entry + I * 16;
        Block.Preds = {static_cast<int>(I - 1)};
        LowOp Add;
        Add.Opcode = NdOp::INT_ADD;
        Add.Output = Value;
        Add.addInput(Value);
        Add.addInput(NdVar::cst(1, 8));
        Block.Ops = {Add, Return};
        Function.Blocks.push_back(std::move(Block));
      }
      auto &Block = Function.Blocks.back();
      if (I + 1 < Blocks) {
        Block.Succs = {static_cast<int>(I + 1)};
        auto &Jump = Block.Ops.back();
        Jump.Opcode = NdOp::BRANCH;
        Jump.NumInputs = 0;
        Jump.addInput(NdVar::cst(Function.Entry + (I + 1) * 16, 8));
      } else if (Temporary) {
        LowOp Copy;
        Copy.Opcode = NdOp::COPY;
        Copy.Output = RCX;
        Copy.addInput(Value);
        Block.Ops.insert(Block.Ops.end() - 1, Copy);
      }
    }
    const GPRExitConstants Expected =
        Temporary ? GPRExitConstants{}
                  : GPRExitConstants{{x86reg::RCX, 27 + Blocks - 1}};
    EXPECT_EQ(localRegisterEffect(Image, Function).ExitConstants, Expected);
    if (!Temporary) {
      auto &Ops = Function.Blocks.front().Ops;
      const LowOp Padding = Ops.front();
      Ops.insert(Ops.begin(), limits::kMaxCallExitConstantOps - Blocks * 2,
                 Padding);
      EXPECT_EQ(localRegisterEffect(Image, Function).ExitConstants, Expected);
      Ops.insert(Ops.begin(), Padding);
      EXPECT_TRUE(localRegisterEffect(Image, Function).ExitConstants.empty());
    }
  }
}

TEST(CallRegisterEffects, ExitConstantsDoNotReplaceABIResultCarriers) {
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  LowFunc Function = makeOneBlockLow(0x1000, "caller", [&](auto Push) {
    Push(NdOp::CALL, RAX, {NdVar::cst(0x2000, 8)});
    Push(NdOp::STORE, {}, {NdVar::cst(0x8000, 8), NdVar::reg(x86reg::RDX, 8)});
    Push(NdOp::STORE, {}, {NdVar::cst(0x8008, 8), NdVar::reg(x86reg::RCX, 8)});
  });
  const std::map<va_t, GPRExitConstants> Constants{
      {0x2000, {{x86reg::RAX, 1}, {x86reg::RDX, 77}, {x86reg::RCX, 27}}}};
  LowToMedConverter Converter;
  Converter.setCallExitConstants(&Constants);
  const MedFunc Med = Converter.convert(Function, Arch::X64, BinaryFormat::ELF);
  unsigned Stores = 0;
  for (const MedBlock &Block : Med.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
        ++Stores;
        if (Op.Inputs[0].ConstVal == 0x8000)
          EXPECT_FALSE(Op.Inputs[1].isConst());
        else {
          ASSERT_TRUE(Op.Inputs[1].isConst());
          EXPECT_EQ(Op.Inputs[1].ConstVal, 27u);
        }
      }
  EXPECT_EQ(Stores, 2u);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  const LowFunc ResultOnly = makeOneBlockLow(0x2000, "result", [&](auto Push) {
    Push(NdOp::COPY, RAX, {NdVar::cst(1, 8)});
    Push(NdOp::COPY, NdVar::reg(x86reg::RDX, 8), {NdVar::cst(77, 8)});
  });
  EXPECT_TRUE(localRegisterEffect(Image, ResultOnly).ExitConstants.empty());
}

TEST(CallRegisterEffects, OverwrittenCopiesDoNotConsumeIncomingArguments) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  const NdVar R8 = NdVar::reg(x86reg::R8, 8);
  const NdVar RBX = NdVar::reg(x86reg::RBX, 8);
  const GPRFamilyMask Args = (1u << (x86reg::RCX / 8)) |
                             (1u << (x86reg::RDX / 8)) |
                             (1u << (x86reg::R8 / 8));
  // An overwritten move, a live store, an intervening call, a partial
  // overwrite, an exit, and an exceptional observation respectively.
  for (unsigned Case = 0; Case < 6; ++Case) {
    SCOPED_TRACE(Case);
    LowFunc Low = makeOneBlockLow(0x1000, "scratch", [&](auto Push) {
      Push(NdOp::COPY, RBX, {R8});
      if (Case == 1)
        Push(NdOp::STORE, {}, {NdVar::reg(x86reg::RDI, 8), RBX});
      if (Case == 2)
        Push(NdOp::INDIR_CALL, NdVar::reg(x86reg::RAX, 8),
             {NdVar::reg(x86reg::R11, 8)});
      if (Case != 4)
        Push(NdOp::COPY, NdVar::reg(x86reg::RBX, Case == 3 ? 1 : 4),
             {NdVar::cst(0, Case == 3 ? 1 : 4)});
    });
    if (Case == 5)
      Low.Blocks.front().ExceptionalSuccs.push_back({-1, 0});
    const auto Summaries = solveCallRegisterEffects(
        {{Low.Entry, localRegisterEffect(Img, Low)}}, Args, Args);
    ASSERT_TRUE(Summaries.EntryReads.count(Low.Entry));
    EXPECT_EQ(Summaries.EntryReads.at(Low.Entry)[x86reg::R8 / 8],
              Case == 0 ? 0u : 8u);
  }
}

TEST(CallRegisterEffects, MayWritesMatchReachabilityAcrossDeepCycles) {
  // The oracle visits reachable definitions independently for each root.
  // It does not share the solver's backwards propagation or fixed point.
  constexpr size_t Count = 321;
  constexpr GPRFamilyMask Volatile = 0x907;
  for (bool Reverse : {false, true})
    for (unsigned Mode = 0; Mode != 5; ++Mode) {
      SCOPED_TRACE(Reverse);
      SCOPED_TRACE(Mode);
      const auto Address = [&](size_t I) {
        return va_t{0x1000} + (Reverse ? Count - I : I) * 0x20;
      };
      std::map<va_t, LocalRegisterEffect> Functions;
      for (size_t I = 0; I != Count; ++I) {
        auto &Effect = Functions[Address(I)];
        Effect.BodyUnknown = false;
        Effect.BodyWrites = I % 47 == 0 ? 1u << (I % 16) : 0;
        if (I % 79 == 0)
          Effect.Writes = 1u << (I % 24);
        if (I + 1 < Count - 2)
          Effect.Callees.insert(Address(I + 1));
        if (I == Count - 3)
          Effect.Callees.insert(Address(Count - 17));
      }
      // Two unrelated definitions must not inherit a cycle's unknown effect.
      auto &Inside = Functions.at(Address(Count - 5));
      if (Mode == 1)
        Inside.Callees.insert(0x100000); // Missing body.
      if (Mode == 2)
        Inside.Unknown = true;
      if (Mode == 3)
        Inside.CallsFixedContract = true;
      if (Mode == 4)
        Inside.BodyUnknown = true;
      const auto Actual = solveCallRegisterEffects(Functions, Volatile, 0);
      for (const auto &[Root, Definition] : Functions) {
        std::set<va_t> Seen;
        std::vector<va_t> Pending{Root};
        GPRFamilyMask Expected = 0, BodyExpected = 0;
        bool Unknown = false, BodyUnknown = false;
        while (!Pending.empty()) {
          const va_t Current = Pending.back();
          Pending.pop_back();
          if (!Seen.insert(Current).second)
            continue;
          const auto Found = Functions.find(Current);
          if (Found == Functions.end()) {
            Unknown = true;
            continue;
          }
          const auto &Effect = Found->second;
          Unknown |= Effect.Unknown;
          BodyUnknown |= Effect.BodyUnknown || Effect.CallsFixedContract;
          Expected |= Effect.Writes;
          BodyExpected |= Effect.BodyWrites;
          if (Effect.CallsFixedContract)
            Expected |= Volatile;
          Pending.insert(Pending.end(), Effect.Callees.begin(),
                         Effect.Callees.end());
        }
        SCOPED_TRACE(Root);
        EXPECT_EQ(Actual.MayWrite.count(Root), Unknown ? 0u : 1u);
        if (!Unknown && Actual.MayWrite.count(Root))
          EXPECT_EQ(Actual.MayWrite.at(Root), Expected);
        BodyUnknown |= Unknown;
        EXPECT_EQ(Actual.BodyMayWrite.count(Root), BodyUnknown ? 0u : 1u);
        if (!BodyUnknown && Actual.BodyMayWrite.count(Root))
          EXPECT_EQ(Actual.BodyMayWrite.at(Root), BodyExpected);
      }
    }
}

TEST(CallRegisterEffects,
     BodyWritesRetainPhysicalWritesAndRejectOpaqueEffects) {
  for (auto Architecture : {Arch::X64, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (unsigned Mode = 0; Mode != 7; ++Mode) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(Mode);
        BinaryImage Image;
        Image.Arch = Architecture;
        Image.Format = Format;
        Image.Bits = Bitness::Bits64;
        const NdVar R = NdVar::reg(24, 8);
        auto F = makeOneBlockLow(0x1000, "physical_writes", [&](auto Push) {
          Push(NdOp::COPY, NdVar::tmp(1, 8), {R});
          Push(NdOp::COPY, NdVar::reg(27, 1), {NdVar::cst(1, 1)});
          Push(NdOp::COPY, R, {NdVar::tmp(1, 8)}); // Restore is still a write.
          if (Mode == 1)
            Push(NdOp::INTRINSIC, {}, {NdVar::cst(0, 8)});
          if (Mode == 2)
            Push(NdOp::ATOMIC_XCHG, NdVar::reg(0, 8),
                 {NdVar::reg(8, 8), NdVar::cst(0, 8)});
          if (Mode == 6)
            Push(NdOp::COPY, NdVar::reg(7, 2), {NdVar::cst(0, 2)});
        });
        if (Mode == 3)
          F.ModuleAnalysisRoots.insert(0x1100);
        if (Mode == 4)
          F.Blocks.front().ExceptionalPreds.emplace_back();
        if (Mode == 5)
          F.Blocks.front().Succs.push_back(99);
        const auto Effects = localRegisterEffect(Image, F);
        const auto Result =
            solveCallRegisterEffects({{F.Entry, Effects}}, 0, 0);
        const bool Known = Mode == 0 || Mode == 6;
        ASSERT_EQ(Result.BodyMayWrite.contains(F.Entry), Known);
        if (Known) {
          uint32_t Expected = 0xFFFF0008u;
          if (Architecture == Arch::X64)
            Expected |= 0x10;
          if (Mode == 6)
            Expected |= 3;
          EXPECT_EQ(Result.BodyMayWrite.at(F.Entry), Expected);
        }
      }
}

TEST(CallRegisterEffects, RetainedReadsFollowChangesThroughACycle) {
  // A and B read each other's inputs. A third function calls A through
  // a known pointer. The fourth is independent of the cycle.
  constexpr va_t A = 0x1000, B = 0x2000, Caller = 0x3000, Other = 0x4000;
  std::map<va_t, std::shared_ptr<const LocalRegisterEffect>> Owners;
  const auto Define = [&](va_t Entry, va_t Target, uint8_t Width,
                          bool Partial = false) {
    auto F = std::make_shared<LocalRegisterEffect>();
    F->UnknownEntryReads = Partial;
    RegisterStep Step;
    Step.Reads[2] = Width;
    if (Entry == Caller) {
      Step.UnknownCall = true;
      Step.ArgumentsFrom = Target;
    } else if (Target != InvalidVA) {
      F->Callees.insert(Target);
      Step.Callee = Target;
    }
    F->Blocks.push_back({{Step}, {}});
    Owners[Entry] = std::move(F);
  };
  Define(A, B, 0);
  Define(B, A, 8);
  Define(Caller, A, 0);
  Define(Other, InvalidVA, 2);
  RetainedCallReads Last;
  const auto Check = [&](uint8_t Expected) {
    LocalRegisterEffectRefs Refs;
    RetainedCallReads Next;
    for (const auto &[Entry, Owner] : Owners) {
      Refs[Entry] = Owner.get();
      Next.Entries[Entry].Owner = Owner;
    }
    const auto Fresh = solveCallRegisterEffects(Refs, 0xffff, 0xff);
    const auto Kept = solveRetainingCallReads(Refs, 0xffff, 0xff, &Last, Next);
    EXPECT_EQ(Kept.EntryReads, Fresh.EntryReads);
    EXPECT_EQ(Kept.MayWrite, Fresh.MayWrite);
    EXPECT_EQ(Kept.Unread, Fresh.Unread);
    ASSERT_TRUE(Kept.EntryReads.count(Caller));
    EXPECT_EQ(Kept.EntryReads.at(Caller)[2], Expected);
    EXPECT_EQ(Kept.EntryReads.at(Other)[2], 2u);
    Last = std::move(Next);
  };
  Check(8);
  Check(8);
  // The old owner can still be alive while a different body is current.
  auto Old = Owners.at(B);
  Define(B, A, 1);
  Check(1);
  // Add an unrelated function as B disappears. The number of entries
  // stays the same but the caller must lose the old input.
  Owners.erase(B);
  Define(0x5000, InvalidVA, 8);
  Check(0);
  Owners.erase(0x5000);
  Check(0);
  Define(B, A, 4, true);
  Check(4);
  Owners[B] = std::move(Old);
  Check(8);
}

TEST(CallRegisterEffects, RetainedDependenciesTrackChangingTailTargets) {
  // Keep the first three bodies alive. A normal call to a pair of
  // tail calls must follow a target that enters and leaves the graph.
  constexpr va_t Caller = 0x4000, Direct = 0x5000, Indirect = 0x6000;
  constexpr va_t Body = 0x1000;
  std::map<va_t, std::shared_ptr<const LocalRegisterEffect>> Owners;
  const auto Define = [&](va_t Entry, RegisterStep Step) {
    auto F = std::make_shared<LocalRegisterEffect>();
    if (Step.Callee != InvalidVA)
      F->Callees.insert(Step.Callee);
    F->Blocks.emplace_back().Steps.push_back(Step);
    Owners[Entry] = std::move(F);
  };
  RegisterStep Call;
  Call.Callee = Direct;
  Define(Caller, Call);
  RegisterStep Tail;
  Tail.Callee = Indirect;
  Tail.TailCallee = true;
  Define(Direct, Tail);
  RegisterStep ThroughSlot;
  ThroughSlot.UnknownTailCall = true;
  ThroughSlot.ArgumentsFrom = Body;
  Define(Indirect, ThroughSlot);

  RetainedCallReads Last;
  for (uint8_t Width : {0, 8, 8, 0, 4, 0}) {
    if (!Width) {
      Owners.erase(Body);
    } else if (!Owners.count(Body)) {
      RegisterStep Read;
      Read.Reads[2] = Width;
      Define(Body, Read);
    }
    LocalRegisterEffectRefs Refs;
    RetainedCallReads Next;
    for (const auto &[Entry, Owner] : Owners) {
      Refs[Entry] = Owner.get();
      Next.Entries[Entry].Owner = Owner;
    }
    const auto Fresh = solveCallRegisterEffects(Refs, 0xffff, 0xff);
    const auto Kept = solveRetainingCallReads(Refs, 0xffff, 0xff, &Last, Next);
    EXPECT_EQ(Kept.EntryReads, Fresh.EntryReads);
    EXPECT_EQ(Kept.MayWrite, Fresh.MayWrite);
    EXPECT_EQ(Kept.EntryReads.count(Direct), unsigned(Width != 0));
    EXPECT_EQ(Kept.EntryReads.count(Indirect), unsigned(Width != 0));
    ASSERT_TRUE(Kept.EntryReads.count(Caller));
    EXPECT_EQ(Kept.EntryReads.at(Caller)[2], Width);
    Last = std::move(Next);
  }
}

TEST(CallRegisterEffects, RetainedReadsStillObserveForwardedStackSlots) {
  // The consumer does not need stack counts, but a register feeding a
  // pushed argument depends on the callee's forwarded stack bound.
  constexpr va_t Caller = 0x1000, Forward = 0x2000, Body = 0x3000;
  auto F = std::make_shared<LocalRegisterEffect>();
  StackSlotArgumentRead Slot;
  Slot.Family = 2;
  Slot.Width = 4;
  Slot.Observers.emplace_back(Forward, 2);
  F->SlotReads.push_back(std::move(Slot));
  RegisterStep Step;
  Step.SlotRead = 0;
  F->Blocks.push_back({{Step}, {}});
  auto Tail = std::make_shared<LocalRegisterEffect>();
  Tail->StackTailCallees.insert(Body);
  RetainedCallReads Previous;
  for (int Count : {2, 3, 0, -1, 1}) {
    auto B = std::make_shared<LocalRegisterEffect>();
    B->UnknownStackReads = Count < 0;
    if (Count >= 0)
      B->StackArgs = Count;
    LocalRegisterEffectRefs Refs = {
        {Caller, F.get()}, {Forward, Tail.get()}, {Body, B.get()}};
    RetainedCallReads Next;
    Next.Entries[Caller].Owner = F;
    Next.Entries[Forward].Owner = Tail;
    Next.Entries[Body].Owner = B;
    const auto Kept =
        solveRetainingCallReads(Refs, 0xffff, 0xff, &Previous, Next,
                                CallRegisterOutput::ReadsAndWrites);
    const auto Fresh = solveCallRegisterEffects(Refs, 0xffff, 0xff);
    EXPECT_EQ(Kept.EntryReads, Fresh.EntryReads);
    ASSERT_TRUE(Kept.EntryReads.contains(Caller));
    EXPECT_EQ(Kept.EntryReads.at(Caller)[2], Count > 2 || Count < 0 ? 4 : 0);
    Previous = std::move(Next);
  }
}

TEST(CallRegisterEffects, UnknownWritesReachAnOtherwiseEmptyCycle) {
  std::map<va_t, LocalRegisterEffect> Bodies;
  for (va_t I = 1; I < 64; ++I)
    Bodies[I].Callees.insert(I + 1);
  Bodies[64].Callees = {1, 65};
  Bodies[65].CallsFixedContract = true;
  Bodies[65].CallClobbers = 2;
  Bodies[66].Writes = 4;
  Bodies[66].BodyWrites = 8;
  for (auto &[Entry, Effect] : Bodies)
    Effect.BodyUnknown = false;
  const auto Check = [&](bool Known, GPRFamilyMask Writes) {
    const auto Summary = solveCallRegisterEffects(Bodies, 0xff, 0xff);
    for (va_t I = 1; I <= 65; ++I) {
      ASSERT_EQ(Summary.MayWrite.contains(I), Known);
      if (Known)
        EXPECT_EQ(Summary.MayWrite.at(I), Writes);
      EXPECT_FALSE(Summary.BodyMayWrite.contains(I));
    }
    EXPECT_EQ(Summary.MayWrite.at(66), 4u);
    EXPECT_EQ(Summary.BodyMayWrite.at(66), 8u);
  };
  Check(true, 2);
  Bodies[65].CallsFixedContract = false;
  Bodies[65].BodyUnknown = true;
  Check(true, 0);
  Bodies[65].Unknown = true;
  Check(false, 0);
  Bodies[65].Unknown = false;
  Bodies[65].BodyUnknown = false;
  Bodies[65].Callees.insert(67);
  Check(false, 0);
}

TEST(CallRegisterEffects, EntryReadsCrossChainsCyclesAndPointerCalls) {
  // 0x1000 calls 0x1100, which calls 0x1200: callers precede their callees
  // in address order.  0x1200 and 0x1300 call each other, and 0x1400 calls
  // through a pointer that starts at 0x1300.  Every one reads what the cycle
  // reads, which settles only after the cycle does.
  auto Family = [](uint64_t RegOff) { return RegOff / 8; };
  auto Call = [](va_t Callee) {
    RegisterStep Step;
    Step.Callee = Callee;
    return Step;
  };
  auto Read = [&](uint64_t RegOff, uint8_t Bytes) {
    RegisterStep Step;
    Step.Reads[Family(RegOff)] = Bytes;
    return Step;
  };
  std::map<va_t, LocalRegisterEffect> Funcs;
  auto Define = [&](va_t Entry, std::vector<RegisterStep> Steps) {
    LocalRegisterEffect &Effect = Funcs[Entry];
    for (const RegisterStep &Step : Steps)
      if (Step.Callee != InvalidVA)
        Effect.Callees.insert(Step.Callee);
    Effect.Blocks.push_back({std::move(Steps), {}});
  };
  Define(0x1000, {Call(0x1100)});
  Define(0x1100, {Call(0x1200)});
  Define(0x1200, {Read(x86reg::RDX, 8), Call(0x1300)});
  Define(0x1300, {Read(x86reg::R8, 4), Call(0x1200)});
  RegisterStep Pointer;
  Pointer.UnknownCall = true;
  Pointer.ArgumentsFrom = 0x1300;
  Define(0x1400, {Pointer});
  const GPRFamilyMask Args =
      (1u << Family(x86reg::RCX)) | (1u << Family(x86reg::RDX)) |
      (1u << Family(x86reg::R8)) | (1u << Family(x86reg::R9));
  const auto Summaries = solveCallRegisterEffects(Funcs, Args, Args);
  for (va_t Entry : {0x1000, 0x1100, 0x1200, 0x1300, 0x1400}) {
    SCOPED_TRACE(Entry);
    ASSERT_TRUE(Summaries.EntryReads.count(Entry));
    const GPRReadWidths &Reads = Summaries.EntryReads.at(Entry);
    EXPECT_EQ(Reads[Family(x86reg::RDX)], 8u);
    EXPECT_EQ(Reads[Family(x86reg::R8)], 4u);
    EXPECT_EQ(Reads[Family(x86reg::RCX)], 0u);
  }
}

TEST(CallRegisterEffects, UnresolvedTailHasNoEntrySummary) {
  std::map<va_t, LocalRegisterEffect> Bodies;
  RegisterStep Tail, Call, Read;
  Tail.UnknownTailCall = true;
  Tail.TailCallee = true;
  Read.Reads[3] = 4;
  Bodies[0x1000].Blocks = {{{Read, Tail}, {}}};
  Call.Callee = 0x1000;
  Bodies[0x2000].Blocks = {{{Call}, {}}};

  // The indirect tail has no target. Its body's certain input still
  // reaches the caller, without publishing a prototype for that body.
  const auto R = solveCallRegisterEffects(Bodies, 0xffff, 0xff);
  EXPECT_FALSE(R.EntryReads.contains(0x1000));
  ASSERT_TRUE(R.EntryReads.contains(0x2000));
  EXPECT_EQ(R.EntryReads.at(0x2000), Read.Reads);
}

TEST(CallRegisterEffects, RecursiveReadersDoNotInheritVariableInputs) {
  // The partial reader makes the solver enter the cycle at 3. The
  // register is in the declared layout, but the call decides whether
  // its variable argument is present. No visit to 4 may take it from 3.
  std::map<va_t, LocalRegisterEffect> F;
  RegisterStep ToPartial, ToThree, ToFour, Read;
  ToPartial.Callee = 2;
  ToThree.Callee = 3;
  ToFour.Callee = 4;
  Read.Reads[1] = 1;
  F[1].Blocks = {{{ToPartial, ToFour}, {}}};
  F[2].UnknownEntryReads = true;
  F[2].Blocks = {{{ToThree}, {}}};
  F[3].Blocks = {{{Read, ToFour}, {}}};
  F[4].Blocks = {{{ToThree}, {}}};
  std::map<va_t, StatedCallRegisters> Stated;
  Stated[3].Parameters[1] = 1;
  Stated[3].VariadicFrom = 1;
  Stated[3].Variable = GPRFamilyMask{1} << 1;
  LocalRegisterEffectRefs Refs;
  for (const auto &[Entry, Effect] : F)
    Refs[Entry] = &Effect;
  const auto Result =
      solveCallRegisterEffects(Refs, 0xff, 0xff, {}, {}, {}, {}, Stated);
  EXPECT_FALSE(Result.EntryReads.count(2));
  EXPECT_EQ(Result.EntryReads.at(3)[1], 1u);
  EXPECT_EQ(Result.EntryReads.at(4)[1], 0u);

  // Dropping both callers changes the visit order in a solver that
  // processes all complete readers first. The cycle has the same inputs.
  Refs.erase(1);
  Refs.erase(2);
  const auto Cycle =
      solveCallRegisterEffects(Refs, 0xff, 0xff, {}, {}, {}, {}, Stated);
  EXPECT_EQ(Cycle.EntryReads.at(3)[1], 1u);
  EXPECT_EQ(Cycle.EntryReads.at(4)[1], 0u);

  Stated[3].Variable = 0;
  const auto Fixed =
      solveCallRegisterEffects(Refs, 0xff, 0xff, {}, {}, {}, {}, Stated);
  EXPECT_EQ(Fixed.EntryReads.at(4)[1], 1u);
}

TEST(CallRegisterEffects, PartialReadersBetweenFixedAndIncompleteEntries) {
  std::map<va_t, LocalRegisterEffect> F;
  RegisterStep Call, Read;
  Call.Callee = 4;
  F[1].Blocks = {{{Call, Call}, {}}};
  F[2].Incomplete = true;
  F[3].Blocks = {{{Call}, {}}};
  F[4].UnknownEntryReads = true;
  Call.Callee = 6;
  F[4].Blocks = {{{Call, Call}, {}}};
  F[5].Incomplete = true;
  Read.Reads[7] = 4;
  Call.Callee = 1;
  F[6].Blocks = {{{Read, Call}, {}}};

  // The fixed entry ignores its own blocks. The partial entry has
  // no published summary, but its certain reads reach both calls to it.
  GPRReadWidths Fixed{};
  Fixed[3] = 8;
  const auto R = solveCallRegisterEffects(F, 0, 0, {}, {{3, Fixed}});
  ASSERT_EQ(R.EntryReads.size(), 3u);
  EXPECT_EQ(R.EntryReads.at(3), Fixed);
  EXPECT_EQ(R.EntryReads.at(6), Read.Reads);
  EXPECT_EQ(R.EntryReads.at(1), Read.Reads);
  EXPECT_FALSE(R.EntryReads.contains(4));
}

TEST(CallRegisterEffects, EntryReadsReachEveryReaderOfACyclicBlock) {
  constexpr uint8_t X0 = kX64VectorFamilyBase;
  const auto Copy = [](uint8_t To, uint8_t From) {
    RegisterStep S;
    S.VectorCopy = {{To, From}};
    S.Kills = GPRFamilyMask(1) << To;
    return S;
  };
  RegisterStep Read;
  Read.Reads[X0] = 8;
  std::map<va_t, LocalRegisterEffect> Funcs;
  // On successive iterations the read depends on xmm0, xmm1, then xmm2.
  Funcs[0x1000].Blocks = {
      {{Read, Copy(X0, X0 + 1), Copy(X0 + 1, X0 + 2)}, {0}}};

  // Both readers of block 1 precede it in the reverse sweep. Its highest
  // reader is the only path to the xmm2 input. Block 4 is unrelated.
  Funcs[0x2000].Blocks = {{{}, {2, 3}},
                          {{Read}, {0}},
                          {{Copy(X0, X0 + 1)}, {1}},
                          {{Copy(X0, X0 + 2)}, {1}},
                          {{Read}, {}}};
  // A change can travel back through several blocks which are read in
  // forward order. A successor past the end contributes nothing.
  RegisterStep Partial;
  Partial.LowWrites[X0] = 4;
  Partial.LowWrites[X0 + 1] = 8;
  RegisterStep Both = Read;
  Both.Reads[X0 + 1] = 8;
  Funcs[0x3000].Blocks = {
      {{Partial}, {3, 4}}, {{Both}, {}}, {{}, {1}}, {{}, {2}}};
  const auto Args = vectorArgumentFamilies(3);
  const auto Summaries = solveCallRegisterEffects(Funcs, Args, Args);
  GPRReadWidths Expected{};
  Expected[X0] = Expected[X0 + 1] = Expected[X0 + 2] = 8;
  EXPECT_EQ(Summaries.EntryReads.at(0x1000), Expected);
  Expected[X0] = 0;
  EXPECT_EQ(Summaries.EntryReads.at(0x2000), Expected);
  EXPECT_EQ(Summaries.EntryReads.at(0x3000), Read.Reads);
}

TEST(CallRegisterEffects, AScalarFloatReadIsTheLowLaneOfItsVectorRegister) {
  // `addsd xmm0, xmm0` reads the low eight bytes of xmm0; the merge that
  // keeps its upper lane observes nothing. Through `movaps xmm1, xmm0` the
  // read of xmm1 is one of xmm0. The RETURN's operands are read by nothing.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;
  const NdVar XMM0 = NdVar::reg(x86reg::XMM0, 16);
  const NdVar XMM1 = NdVar::reg(x86reg::XMM1, 16);
  const GPRFamilyMask Args =
      (1u << (x86reg::RDI / 8)) | vectorArgumentFamilies(8);
  for (bool ThroughCopy : {false, true}) {
    SCOPED_TRACE(ThroughCopy);
    LowFunc Low = makeOneBlockLow(0x1000, "twice", [&](auto Push) {
      if (ThroughCopy)
        Push(NdOp::COPY, XMM1, {XMM0});
      Push(NdOp::SUBBYTES, NdVar::tmp(1, 8),
           {ThroughCopy ? XMM1 : XMM0, NdVar::cst(0, 4)});
      Push(NdOp::FLOAT_ADD, NdVar::tmp(2, 8),
           {NdVar::tmp(1, 8), NdVar::tmp(1, 8)});
      Push(NdOp::SUBBYTES, NdVar::tmp(3, 8), {XMM0, NdVar::cst(8, 4)});
      Push(NdOp::CONCAT, XMM0, {NdVar::tmp(3, 8), NdVar::tmp(2, 8)});
      Push(NdOp::RETURN, NdVar{}, {NdVar::reg(x86reg::RAX, 8)});
    });
    const auto Summaries = solveCallRegisterEffects(
        {{0x1000, localRegisterEffect(Img, Low)}}, Args, Args);
    const GPRReadWidths &Reads = Summaries.EntryReads.at(0x1000);
    EXPECT_EQ(Reads[kX64VectorFamilyBase], 8u);
    EXPECT_EQ(Reads[kX64VectorFamilyBase + 1], 0u);
    EXPECT_EQ(Reads[x86reg::RAX / 8], 0u);
  }
}

TEST(CallRegisterEffects, OnlyAnALReadCountsVariadicVectorArguments) {
  // A System V variadic prologue tests AL; the alignment `push rax` before
  // a call reads all of RAX and passes nothing.
  const CallArgumentConvention *SysV =
      callArgumentConvention(Arch::X64, BinaryFormat::ELF);
  ASSERT_TRUE(SysV && SysV->SummaryListsNoParameters);
  GPRReadWidths Reads{};
  Reads[x86reg::RAX / 8] = 1;
  EXPECT_TRUE(SysV->SummaryListsNoParameters(Reads));
  Reads[x86reg::RAX / 8] = 8;
  EXPECT_FALSE(SysV->SummaryListsNoParameters(Reads));
}

namespace {
BinaryImage win64Image() {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  return Img;
}

const NdVar Rsp = NdVar::reg(x86reg::RSP, 8);

/// `sub rsp, 18h; mov rax, [rsp+Displacement]`.
LowFunc stackLoad(va_t Entry, uint64_t Displacement) {
  return makeOneBlockLow(Entry, "stack_load", [&](auto Push) {
    Push(NdOp::INT_SUB, Rsp, {Rsp, NdVar::cst(0x18, 8)});
    Push(NdOp::COPY, NdVar::tmp(1, 8), {Rsp});
    Push(NdOp::INT_ADD, NdVar::tmp(1, 8),
         {NdVar::tmp(1, 8), NdVar::cst(Displacement, 8)});
    Push(NdOp::LOAD, NdVar::reg(x86reg::RAX, 8), {NdVar::tmp(1, 8)});
  });
}
} // namespace

TEST(CallRegisterEffects, StackProbeIsNoCall) {
  // `mov eax, 2000h; call __chkstk; sub rsp, rax`: the probe returns with
  // every register as it found them, so it is no callee of the summary and
  // lowers to nothing.  The same call is an ordinary one in an ELF image,
  // where no helper of that name is a stack probe, and under a name only an
  // analysis guessed.
  for (const auto &[Format, Origin] :
       {std::pair{BinaryFormat::COFF, NameOrigin::Stated},
        std::pair{BinaryFormat::ELF, NameOrigin::Stated},
        std::pair{BinaryFormat::COFF, NameOrigin::Analysis}}) {
    SCOPED_TRACE(static_cast<int>(Format));
    BinaryImage Img = win64Image();
    Img.Format = Format;
    Symbol Probe;
    Probe.Name = "__chkstk";
    Probe.Addr = 0x2000;
    Probe.Origin = Origin;
    Img.Symbols.push_back(Probe);
    const NdVar Rax = NdVar::reg(x86reg::RAX, 8);
    LowFunc Low = makeOneBlockLow(0x1000, "large_frame", [&](auto Push) {
      Push(NdOp::COPY, Rax, {NdVar::cst(0x2000, 8)});
      Push(NdOp::CALL, NdVar{}, {NdVar::cst(0x2000, 8)});
      Push(NdOp::INT_SUB, Rsp, {Rsp, Rax});
    });
    const bool Elided =
        Format == BinaryFormat::COFF && Origin == NameOrigin::Stated;
    EXPECT_EQ(localRegisterEffect(Img, Low).Callees.count(0x2000),
              Elided ? 0u : 1u);
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Img);
    const MedFunc Med = Converter.convert(Low, Arch::X64);
    bool Calls = false;
    for (const MedBlock &Block : Med.Blocks)
      for (const MedOp &Op : Block.Ops)
        Calls |= Op.Opcode == NdOp::CALL;
    EXPECT_EQ(Calls, !Elided);
  }
}

TEST(CallRegisterEffects, StackProbeIndexAnswersAsTheLiveLookup) {
  // The index decides once each address an export or symbol names as a
  // helper; every other address is none.  The first export with a name, or
  // else the first symbol (a section's own aside) when stated, is the name.
  BinaryImage Img = win64Image();
  const auto AddSymbol = [&](const char *Name, va_t Addr,
                             NameOrigin Origin = NameOrigin::Stated,
                             bool IsSection = false) {
    Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Addr;
    Sym.Origin = Origin;
    Sym.IsSection = IsSection;
    Img.Symbols.push_back(Sym);
  };
  const auto AddExport = [&](const char *Name, va_t Addr) {
    Export Exp;
    Exp.Name = Name;
    Exp.Addr = Addr;
    Img.Exports.push_back(Exp);
  };
  AddSymbol("__chkstk", 0x2000);
  AddExport("", 0x2100);
  AddSymbol("__chkstk", 0x2100);
  AddExport("Other", 0x2200);
  AddSymbol("__chkstk", 0x2200);
  AddSymbol("Other", 0x2300);
  AddSymbol("__chkstk", 0x2300);
  AddSymbol(".text", 0x2400, NameOrigin::Stated, /*IsSection=*/true);
  AddSymbol("__chkstk", 0x2400);
  AddSymbol("__chkstk", 0x2500, NameOrigin::Analysis);
  AddExport("__chkstk", 0x2600);
  AddExport("___chkstk", 0x2700);
  AddSymbol("__alloca_probe", 0x2800);
  const va_t Targets[] = {0x2000, 0x2100, 0x2200, 0x2300, 0x2400,
                          0x2500, 0x2600, 0x2700, 0x2800, 0x2900};
  const libc::StackProbeIndex Index(Img);
  for (va_t Target : Targets) {
    SCOPED_TRACE(Target);
    EXPECT_EQ(Index.effect(Img, Target), libc::stackProbeEffect(Img, Target));
  }
  EXPECT_EQ(Index.effect(Img, 0x2100), libc::StackProbeEffect::Probe);
  EXPECT_EQ(Index.effect(Img, 0x2200), std::nullopt);
  EXPECT_EQ(Index.effect(Img, 0x2300), std::nullopt);
  EXPECT_EQ(Index.effect(Img, 0x2400), libc::StackProbeEffect::Probe);
  EXPECT_EQ(Index.effect(Img, 0x2700), libc::StackProbeEffect::Allocate);
  EXPECT_EQ(Index.effect(Img, 0x2800), std::nullopt);

  // Another image takes the live lookup, which here finds an x86 helper.
  BinaryImage X86 = win64Image();
  X86.Arch = Arch::X86;
  X86.Symbols = Img.Symbols;
  X86.Exports = Img.Exports;
  EXPECT_EQ(Index.effect(X86, 0x2800), libc::StackProbeEffect::Allocate);
  EXPECT_EQ(libc::StackProbeIndex(X86).effect(X86, 0x2800),
            libc::StackProbeEffect::Allocate);

  // A summary given the index elides the probe exactly as the live lookup.
  const NdVar Rax = NdVar::reg(x86reg::RAX, 8);
  for (va_t Target : Targets) {
    SCOPED_TRACE(Target);
    LowFunc Low = makeOneBlockLow(0x1000, "large_frame", [&](auto Push) {
      Push(NdOp::COPY, Rax, {NdVar::cst(0x2000, 8)});
      Push(NdOp::CALL, NdVar{}, {NdVar::cst(Target, 8)});
      Push(NdOp::INT_SUB, Rsp, {Rsp, Rax});
    });
    EXPECT_EQ(localRegisterEffect(Img, Low, nullptr, nullptr, nullptr, &Index)
                  .Callees,
              localRegisterEffect(Img, Low).Callees);
  }
}

// A summary tracks the general registers whole and each of xmm0..xmm7 by its
// low sixteen bytes: a call to a callee that never writes a family keeps
// exactly those bytes.
TEST(CallRegisterEffects, APreservedFamilyKeepsTheBytesItTracks) {
  const uint64_t XMM1 = x86reg::VectorBase + x86reg::VectorRegStride;
  const uint32_t KeepsRAXAndXMM1 =
      (uint32_t(1) << *gprFamilyOf(Arch::X64, x86reg::RAX)) |
      (uint32_t(1) << registerFamilyOf(Arch::X64, XMM1)->first);
  EXPECT_TRUE(
      callPreservesRegisterBytes(Arch::X64, KeepsRAXAndXMM1, x86reg::RAX, 8));
  EXPECT_FALSE(callPreservesRegisterBytes(Arch::X64, KeepsRAXAndXMM1,
                                          x86reg::RAX + 7, 2));
  EXPECT_FALSE(
      callPreservesRegisterBytes(Arch::X64, KeepsRAXAndXMM1, x86reg::RAX, 0));
  EXPECT_TRUE(callPreservesRegisterBytes(Arch::X64, KeepsRAXAndXMM1, XMM1, 16));
  EXPECT_TRUE(
      callPreservesRegisterBytes(Arch::X64, KeepsRAXAndXMM1, XMM1 + 8, 8));
  // The upper half of ymm1 is no part of the family (vzeroupper writes it).
  EXPECT_FALSE(
      callPreservesRegisterBytes(Arch::X64, KeepsRAXAndXMM1, XMM1, 32));
  EXPECT_FALSE(callPreservesRegisterBytes(Arch::X64, KeepsRAXAndXMM1,
                                          x86reg::VectorBase, 16));
  EXPECT_FALSE(callPreservesRegisterBytes(Arch::X64, 0, XMM1, 16));
  // AArch64 X0-X15 share these families. X16 and SP stay untracked.
  EXPECT_TRUE(
      callPreservesRegisterBytes(Arch::AArch64, uint32_t(1) << 0, 0, 8));
  EXPECT_FALSE(callPreservesRegisterBytes(Arch::AArch64, ~uint32_t(1), 0, 8));
  EXPECT_FALSE(
      callPreservesRegisterBytes(Arch::AArch64, ~uint32_t(0), 16 * 8, 8));
  EXPECT_FALSE(callPreservesRegisterBytes(Arch::AArch64, ~uint32_t(0), 248, 8));
}

TEST(CallRegisterEffects, FixedEntriesStopUnknownTailDependencies) {
  // An alternating chain of direct and function-pointer tail calls.
  // Its last target is missing. A fixed contract in the middle must
  // stop propagation at that entry, independently for stack and GPRs.
  std::map<va_t, LocalRegisterEffect> Functions;
  for (va_t I = 1; I <= 64; ++I) {
    auto &F = Functions[I];
    F.StackTailCallees.insert(I + 1);
    RegisterStep Tail;
    if (I % 2) {
      Tail.UnknownTailCall = true;
      Tail.ArgumentsFrom = I + 1;
    } else {
      Tail.TailCallee = true;
      Tail.Callee = I + 1;
    }
    F.Blocks.emplace_back().Steps.push_back(Tail);
  }
  const auto Unknown = solveCallRegisterEffects(Functions, 0xff, 0xff);
  EXPECT_TRUE(Unknown.EntryReads.empty());
  EXPECT_TRUE(Unknown.EntryStackArgs.empty());
  Functions[4].StackArgs = 7;
  Functions[32].UnknownStackReads = true;
  const auto Fixed = solveCallRegisterEffects(
      Functions, 0xff, 0xff, {}, {{17, GPRReadWidths{}}}, {{32, 3}});
  ASSERT_EQ(Fixed.EntryReads.size(), 17u);
  ASSERT_EQ(Fixed.EntryStackArgs.size(), 32u);
  EXPECT_TRUE(Fixed.EntryReads.count(1));
  EXPECT_FALSE(Fixed.EntryReads.count(18));
  EXPECT_EQ(Fixed.EntryStackArgs.at(1), 7);
  EXPECT_EQ(Fixed.EntryStackArgs.at(5), 3);

  // Close the same chain into a cycle. The largest local stack read
  // now reaches every member, including the last one.
  Functions[32].UnknownStackReads = false;
  Functions[64].StackTailCallees = {1};
  Functions[64].Blocks[0].Steps[0].Callee = 1;
  const auto Cycle = solveCallRegisterEffects(Functions, 0xff, 0xff);
  ASSERT_EQ(Cycle.EntryReads.size(), 64u);
  ASSERT_EQ(Cycle.EntryStackArgs.size(), 64u);
  for (const auto &[Entry, Count] : Cycle.EntryStackArgs)
    EXPECT_EQ(Count, 7) << Entry;
}

TEST(CallRegisterEffects, PlainReadsCrossByteGroupsButStopAtCalls) {
  LocalRegisterEffect Effect;
  Effect.Blocks.resize(1);
  auto &Steps = Effect.Blocks.front().Steps;
  Steps.resize(6);
  Steps[0].Kills = GPRFamilyMask{1} << 7;
  Steps[0].LowWrites[8] = 2;
  Steps[0].LowWrites[15] = 2;
  // Leave an empty step inside the run. The vector families start at 16.
  Steps[2].Reads[7] = 8;
  Steps[2].Reads[8] = 2;
  Steps[2].Reads[15] = 4;
  Steps[2].Reads[16] = 16;
  Steps[2].Reads.back() = 8;
  Steps[3].Callee = 0x8000;
  Steps[4].Reads[7] = 8;
  Steps[5].Reads[16] = 4;

  joinPlainSteps(Effect);
  ASSERT_EQ(Steps.size(), 3u);
  GPRReadWidths Before{}, After{};
  Before[15] = 4;
  Before[16] = 16;
  Before.back() = 8;
  After[7] = 8;
  After[16] = 4;
  EXPECT_EQ(Steps[0].Reads, Before);
  EXPECT_EQ(Steps[0].Kills, GPRFamilyMask{1} << 7);
  EXPECT_EQ(Steps[1].Callee, 0x8000u);
  EXPECT_EQ(Steps[2].Reads, After);
}

TEST(CallRegisterEffects, JoinedPlainStepsSolveAsTheirSteps) {
  // Runs of steps that read, kill and partly write register families,
  // between calls that keep or change some of them, before a block whose
  // reads make bytes live after the runs: joined or not, a solve gives the
  // same reads and writes.
  std::mt19937 Random(20261019);
  const auto Pick = [&](std::initializer_list<uint8_t> Values) {
    return *(Values.begin() + Random() % Values.size());
  };
  const auto PlainStep = [&] {
    RegisterStep Step;
    for (size_t Family = 0; Family < Step.Reads.size(); ++Family) {
      if (Random() % 3 == 0)
        Step.Reads[Family] = Pick({1, 2, 4, 8, 16});
      if (Random() % 4 == 0)
        Step.LowWrites[Family] = Pick({1, 2, 4});
      if (Random() % 6 == 0)
        Step.Kills |= GPRFamilyMask(1) << Family;
    }
    return Step;
  };
  LocalRegisterEffect Callee;
  Callee.Writes = (GPRFamilyMask(1) << 1) | (GPRFamilyMask(1) << 18);
  Callee.Blocks.resize(1);
  Callee.Blocks[0].Steps.push_back(PlainStep());
  for (int Trial = 0; Trial < 500; ++Trial) {
    SCOPED_TRACE(Trial);
    LocalRegisterEffect Caller;
    Caller.Blocks.resize(3);
    Caller.Blocks[0].Succs = {1, 2};
    Caller.Blocks[1].Succs = {2};
    for (RegisterBlock &Block : Caller.Blocks) {
      const int Count = static_cast<int>(Random() % 12);
      for (int I = 0; I < Count; ++I) {
        if (Random() % 5 == 0) {
          RegisterStep Call = PlainStep();
          Call.Callee = 0x2000;
          Caller.Callees.insert(0x2000);
          Block.Steps.push_back(Call);
        } else {
          Block.Steps.push_back(PlainStep());
        }
      }
    }
    LocalRegisterEffect Joined = Caller;
    joinPlainSteps(Joined);
    size_t Steps = 0, JoinedSteps = 0;
    for (size_t B = 0; B < Caller.Blocks.size(); ++B) {
      Steps += Caller.Blocks[B].Steps.size();
      JoinedSteps += Joined.Blocks[B].Steps.size();
    }
    EXPECT_LE(JoinedSteps, Steps);
    const auto Solve = [&](const LocalRegisterEffect &Effect) {
      return solveCallRegisterEffects({{0x1000, Effect}, {0x2000, Callee}},
                                      /*VolatileFamilies=*/0x00FF0F07,
                                      /*ArgumentFamilies=*/0x00FF0306);
    };
    const CallRegisterSummaries Original = Solve(Caller);
    const CallRegisterSummaries Result = Solve(Joined);
    EXPECT_EQ(Result.EntryReads, Original.EntryReads);
    EXPECT_EQ(Result.MayWrite, Original.MayWrite);
    EXPECT_EQ(Result.EntryStackArgs, Original.EntryStackArgs);
  }
}

TEST(CallRegisterEffects, MaskedByteMergeIsALowWrite) {
  // `setbe r8b` lifts as `t = r8 & ~0xFF; u = t | flag; r8 = u` in one
  // instruction.  The old R8 reaches only bytes no later `test r8b, r8b`
  // reads, so R8 is not an argument -- unless a later read needs them.
  const BinaryImage Img = win64Image();
  const NdVar R8 = NdVar::reg(x86reg::R8, 8);
  auto Summary = [&](uint16_t ReadWidth, bool SameRegister) {
    LowFunc Low = makeOneBlockLow(0x1000, "set_byte", [&](auto Push) {
      Push(NdOp::INT_AND, NdVar::tmp(1, 8),
           {R8, NdVar::cst(0xFFFFFFFFFFFFFF00ULL, 8)});
      Push(NdOp::INT_OR, NdVar::tmp(2, 8),
           {NdVar::tmp(1, 8), NdVar::cst(1, 8)});
      Push(NdOp::COPY, SameRegister ? R8 : NdVar::reg(x86reg::R9, 8),
           {NdVar::tmp(2, 8)});
      Push(NdOp::INT_AND, NdVar::tmp(3, ReadWidth),
           {NdVar::reg(x86reg::R8, ReadWidth),
            NdVar::reg(x86reg::R8, ReadWidth)});
    });
    LowBlock &Block = Low.Blocks.front();
    for (uint64_t First : {0, 3}) {
      LowInstructionBoundary Boundary;
      Boundary.Address = 0x1000 + First;
      Boundary.Size = 3;
      Boundary.FirstOp = First;
      Boundary.OpCount = First == 0 ? 3 : Block.Ops.size() - 3;
      Block.InstructionBoundaries.push_back(Boundary);
    }
    const GPRFamilyMask Args =
        (1u << (x86reg::RCX / 8)) | (1u << (x86reg::RDX / 8)) |
        (1u << (x86reg::R8 / 8)) | (1u << (x86reg::R9 / 8));
    const auto Summaries = solveCallRegisterEffects(
        {{0x1000, localRegisterEffect(Img, Low)}}, Args, Args);
    return Summaries.EntryReads.at(0x1000)[x86reg::R8 / 8];
  };
  EXPECT_EQ(Summary(1, true), 0u);
  EXPECT_EQ(Summary(8, true), 8u);
  // A merge into another register reads all of R8.
  EXPECT_EQ(Summary(1, false), 8u);
}

TEST(CallRegisterEffects, ASyscallReadsOnlyItsOwnArguments) {
  // `mov eax, N; syscall`: the lifter keeps all six argument registers live,
  // packing RDX:RSI and R8:R10.  Linux exit (60) reads only RDI; a number
  // the arity table does not list may read every argument register.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;
  Img.ELFMetadata.emplace();
  auto Reads = [&](uint64_t Number) {
    LowFunc Low = makeOneBlockLow(0x1000, "sys", [&](auto Push) {
      Push(NdOp::COPY, NdVar::reg(x86reg::RAX, 8), {NdVar::cst(Number, 8)});
      Push(NdOp::CONCAT, NdVar::tmp(1, 16),
           {NdVar::reg(x86reg::RDX, 8), NdVar::reg(x86reg::RSI, 8)});
      Push(NdOp::CONCAT, NdVar::tmp(2, 16),
           {NdVar::reg(x86reg::R8, 8), NdVar::reg(x86reg::R10, 8)});
      Push(NdOp::INTRINSIC, NdVar::tmp(3, 16),
           {NdVar::cst(static_cast<uint64_t>(Intrinsic::X64Syscall), 2),
            NdVar::reg(x86reg::RAX, 8), NdVar::reg(x86reg::RDI, 8),
            NdVar::tmp(1, 16), NdVar::tmp(2, 16), NdVar::reg(x86reg::R9, 8)});
    });
    LowBlock &Block = Low.Blocks.front();
    for (const auto [First, Count] :
         {std::pair<size_t, size_t>{0, 1}, {1, 3}, {4, 1}}) {
      LowInstructionBoundary Boundary;
      Boundary.Address = 0x1000 + First;
      Boundary.Size = 1;
      Boundary.FirstOp = First;
      Boundary.OpCount = Count;
      Block.InstructionBoundaries.push_back(Boundary);
    }
    const GPRFamilyMask Args =
        (1u << (x86reg::RDI / 8)) | (1u << (x86reg::RSI / 8)) |
        (1u << (x86reg::RDX / 8)) | (1u << (x86reg::RCX / 8)) |
        (1u << (x86reg::R8 / 8)) | (1u << (x86reg::R9 / 8));
    return solveCallRegisterEffects({{0x1000, localRegisterEffect(Img, Low)}},
                                    Args, Args)
        .EntryReads.at(0x1000);
  };
  const GPRReadWidths Exit = Reads(60);
  EXPECT_EQ(Exit[x86reg::RDI / 8], 8u);
  for (uint64_t Register :
       {x86reg::RSI, x86reg::RDX, x86reg::R10, x86reg::R8, x86reg::R9})
    EXPECT_EQ(Exit[Register / 8], 0u) << Register;
  const GPRReadWidths Unlisted = Reads(0x7FFF);
  for (uint64_t Register : {x86reg::RDI, x86reg::RSI, x86reg::RDX, x86reg::R10,
                            x86reg::R8, x86reg::R9})
    EXPECT_EQ(Unlisted[Register / 8], 8u) << Register;
  // munmap (11) reads RSI but not RDX, and rt_sigaction (13) R10 but not R8:
  // a pair's half the call ignores is no read either.
  const GPRReadWidths Munmap = Reads(11);
  for (uint64_t Register : {x86reg::RDI, x86reg::RSI})
    EXPECT_EQ(Munmap[Register / 8], 8u) << Register;
  for (uint64_t Register : {x86reg::RDX, x86reg::R10, x86reg::R8, x86reg::R9})
    EXPECT_EQ(Munmap[Register / 8], 0u) << Register;
  const GPRReadWidths Sigaction = Reads(13);
  for (uint64_t Register : {x86reg::RDI, x86reg::RSI, x86reg::RDX, x86reg::R10})
    EXPECT_EQ(Sigaction[Register / 8], 8u) << Register;
  for (uint64_t Register : {x86reg::R8, x86reg::R9})
    EXPECT_EQ(Sigaction[Register / 8], 0u) << Register;
}

TEST(MedCallingConv, ASyscallTakesOnlyItsOwnArgumentsAsParameters) {
  // ASyscallReadsOnlyItsOwnArguments' body, converted to MedIR.  Linux exit
  // (60) reads RDI alone, so the routine takes RDI and nothing else, and the
  // syscall's other operands pass zero.  Read whole, R8:R10 and R9 gave a
  // routine that makes a syscall every System V position up to R9, as Go's
  // `runtime.exit` printed `runtime_exit(0, 0, 0, 0, 0, 0, 2)`.  A number the
  // arity table does not list, or an image for another system, keeps every
  // operand.
  auto Lift = [](uint64_t Number, uint8_t OSABI) {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Format = BinaryFormat::ELF;
    Img.ELFMetadata.emplace();
    Img.ELFMetadata->OSABI = OSABI;
    LowFunc Low = makeOneBlockLow(0x1000, "sys", [&](auto Push) {
      Push(NdOp::COPY, NdVar::reg(x86reg::RAX, 8), {NdVar::cst(Number, 8)});
      Push(NdOp::CONCAT, NdVar::tmp(1, 16),
           {NdVar::reg(x86reg::RDX, 8), NdVar::reg(x86reg::RSI, 8)});
      Push(NdOp::CONCAT, NdVar::tmp(2, 16),
           {NdVar::reg(x86reg::R8, 8), NdVar::reg(x86reg::R10, 8)});
      Push(NdOp::INTRINSIC, NdVar::tmp(3, 16),
           {NdVar::cst(static_cast<uint64_t>(Intrinsic::X64Syscall), 2),
            NdVar::reg(x86reg::RAX, 8), NdVar::reg(x86reg::RDI, 8),
            NdVar::tmp(1, 16), NdVar::tmp(2, 16), NdVar::reg(x86reg::R9, 8)});
    });
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Img);
    return Converter.convert(Low, Arch::X64, BinaryFormat::ELF);
  };
  auto SyscallOf = [](const MedFunc &F) -> const MedOp * {
    for (const MedBlock &Block : F.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
            Op.Inputs[0].isConst() &&
            static_cast<Intrinsic>(Op.Inputs[0].ConstVal) ==
                Intrinsic::X64Syscall)
          return &Op;
    return nullptr;
  };
  constexpr uint8_t SystemV = 0, FreeBSD = 9;
  const MedFunc Exit = Lift(60, SystemV);
  ASSERT_EQ(Exit.Params.size(), 1u);
  EXPECT_EQ(Exit.Params[0].RegOff, x86reg::RDI);
  const MedOp *Syscall = SyscallOf(Exit);
  ASSERT_NE(Syscall, nullptr);
  ASSERT_EQ(Syscall->NumInputs, 6u);
  EXPECT_FALSE(Syscall->Inputs[2].isConst());
  for (unsigned I = 3; I < 6; ++I)
    EXPECT_TRUE(Syscall->Inputs[I].isConst() &&
                Syscall->Inputs[I].ConstVal == 0)
        << I;
  // munmap (11) takes RDI and RSI, not RDX, which its pair also carries: the
  // routine took a third parameter.
  const MedFunc Munmap = Lift(11, SystemV);
  ASSERT_EQ(Munmap.Params.size(), 2u);
  EXPECT_EQ(Munmap.Params[0].RegOff, x86reg::RDI);
  EXPECT_EQ(Munmap.Params[1].RegOff, x86reg::RSI);
  for (const auto &[Number, OSABI] :
       {std::pair<uint64_t, uint8_t>{0x7FFF, SystemV}, {60, FreeBSD}}) {
    SCOPED_TRACE(Number);
    const MedFunc Kept = Lift(Number, OSABI);
    bool TakesR9 = false;
    for (const MedVar &Param : Kept.Params)
      TakesR9 |= Param.RegOff == x86reg::R9;
    EXPECT_TRUE(TakesR9) << Kept.Params.size();
  }
}

TEST(CallRegisterEffects, AZeroIdiomReadsNothing) {
  // `pxor xmm0, xmm0` lifts as a self-XOR.  LowToMed folds it to zero, so
  // the summary takes it as no read of XMM0 either; otherwise every caller
  // passes XMM0, and so do their callers.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;
  Img.ELFMetadata.emplace();
  const NdVar Xmm0 = NdVar::reg(x86reg::VectorBase, 16);
  LowFunc Low = makeOneBlockLow(0x1000, "zero", [&](auto Push) {
    Push(NdOp::INT_XOR, Xmm0, {Xmm0, Xmm0});
    Push(NdOp::STORE, NdVar(), {NdVar::reg(x86reg::RDI, 8), Xmm0});
  });
  const GPRFamilyMask Args =
      (1u << (x86reg::RDI / 8)) | (1u << (x86reg::RSI / 8)) |
      (1u << (x86reg::RDX / 8)) | (1u << (x86reg::RCX / 8)) |
      (1u << (x86reg::R8 / 8)) | (1u << (x86reg::R9 / 8));
  const GPRReadWidths Reads =
      solveCallRegisterEffects({{0x1000, localRegisterEffect(Img, Low)}}, Args,
                               Args)
          .EntryReads.at(0x1000);
  EXPECT_EQ(Reads[x86reg::RDI / 8], 8u);
  EXPECT_EQ(Reads[kX64VectorFamilyBase], 0u);
}

TEST(CallRegisterEffects, VzeroupperKeepsTheLowLanesInPlace) {
  // `vzeroupper` lifts as ZMMn = ZEXT(XMMn) for each register: it keeps the
  // low lanes, which is no read of them; a later read of those lanes still
  // reads the incoming value.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;
  Img.ELFMetadata.emplace();
  const NdVar Xmm1 = NdVar::reg(x86reg::VectorBase + 64, 16);
  const NdVar Zmm1 = NdVar::reg(x86reg::VectorBase + 64, 64);
  auto Reads = [&](bool ReadAfter) {
    LowFunc Low = makeOneBlockLow(0x1000, "vz", [&](auto Push) {
      Push(NdOp::INT_ZEXT, Zmm1, {Xmm1});
      if (ReadAfter)
        Push(NdOp::STORE, NdVar(), {NdVar::reg(x86reg::RDI, 8), Xmm1});
    });
    const GPRFamilyMask Args =
        (1u << (x86reg::RDI / 8)) | (1u << (x86reg::RSI / 8)) |
        (1u << (x86reg::RDX / 8)) | (1u << (x86reg::RCX / 8)) |
        (1u << (x86reg::R8 / 8)) | (1u << (x86reg::R9 / 8));
    return solveCallRegisterEffects({{0x1000, localRegisterEffect(Img, Low)}},
                                    Args, Args)
        .EntryReads.at(0x1000)[kX64VectorFamilyBase + 1];
  };
  EXPECT_EQ(Reads(false), 0u);
  EXPECT_EQ(Reads(true), 16u);
}

TEST(CallRegisterEffects, AVectorRegisterTheBodyReadsIsAParameter) {
  // The summary of what a function reads of its caller's registers keeps out
  // what a call passes on to code that reads none of it.  What the function
  // stores itself is a parameter whatever the summary lists.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  const NdVar Xmm1 = NdVar::reg(x86reg::VectorBase + 64, 16);
  LowFunc Low = makeOneBlockLow(0x1000, "store", [&](auto Push) {
    Push(NdOp::SUBBYTES, NdVar::tmp(1, 4), {Xmm1, NdVar::cst(0, 4)});
    Push(NdOp::STORE, NdVar(), {NdVar::reg(x86reg::RCX, 8), NdVar::tmp(1, 4)});
    Push(NdOp::RETURN, NdVar(), {NdVar::reg(x86reg::RAX, 8)});
  });
  std::map<va_t, GPRReadWidths> Reads;
  Reads[0x1000][x86reg::RCX / 8] = 8;
  for (const uint8_t Listed : {0, 4}) {
    SCOPED_TRACE(unsigned(Listed));
    Reads[0x1000][kX64VectorFamilyBase + 1] = Listed;
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Img);
    Converter.setCallEntryReadGPRs(&Reads);
    const MedFunc Func = Converter.convert(Low, Img.Arch, Img.Format);
    ASSERT_EQ(Func.Params.size(), 2u);
    EXPECT_EQ(Func.Params[0].RegOff, x86reg::RCX);
    EXPECT_EQ(Func.Params[1].RegOff, x86reg::VectorBase + 64);
  }
}

TEST(CallRegisterEffects, ADeclaredLiveScalarReplacesOnlyItsIntegerGap) {
  // A downstream call can make the summary list both banks for position
  // two. The entry reads XMM1 and R8, with no value in RDX unless the
  // body actually reads it. Never append the double after R8.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  const auto Xmm1 = x86reg::VectorBase + 64;
  const auto Base = NdVar::reg(x86reg::RCX, 8);
  std::map<va_t, GPRReadWidths> Reads;
  for (auto Reg : {x86reg::RCX, x86reg::RDX, x86reg::R8})
    Reads[0x1000][Reg / 8] = 8;
  Reads[0x1000][kX64VectorFamilyBase + 1] = 8;
  using Kind = SourceABICarrierKind;
  std::map<va_t, FloatingCallArguments> Signatures;
  Signatures[0x1000].Scalars = {{Kind::IntegerRegister, x86reg::RCX, 0, 8},
                                {Kind::FloatingRegister, Xmm1, 0, 8, true},
                                {Kind::IntegerRegister, x86reg::R8, 0, 8}};
  enum Case { Fixed, BothLive, WrongWidth, WrongRegister, Unstated };
  for (auto C : {Fixed, BothLive, WrongWidth, WrongRegister, Unstated}) {
    SCOPED_TRACE(C);
    auto Low = makeOneBlockLow(0x1000, "write_values", [&](auto Push) {
      Push(NdOp::SUBBYTES, NdVar::tmp(1, 8),
           {NdVar::reg(Xmm1, 16), NdVar::cst(0, 4)});
      Push(NdOp::STORE, NdVar(), {Base, NdVar::tmp(1, 8)});
      Push(NdOp::STORE, NdVar(), {Base, NdVar::reg(x86reg::R8, 8)});
      if (C == BothLive)
        Push(NdOp::STORE, NdVar(), {Base, NdVar::reg(x86reg::RDX, 8)});
      Push(NdOp::RETURN, NdVar(), {NdVar::reg(x86reg::RAX, 8)});
    });
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Img);
    Converter.setCallEntryReadGPRs(&Reads);
    auto Declared = Signatures;
    if (C == WrongWidth)
      Declared[0x1000].Scalars[1].Bytes = 4;
    if (C == WrongRegister)
      Declared[0x1000].Scalars[1].Register = x86reg::VectorBase;
    if (C != Unstated)
      Converter.setCallEntryFloatingArguments(&Declared);
    const MedFunc F = Converter.convert(Low, Img.Arch, Img.Format);
    ASSERT_EQ(F.Params.size(), C == Fixed ? 3u : 4u);
    EXPECT_EQ(F.Params[0].RegOff, x86reg::RCX);
    EXPECT_EQ(F.Params[1].RegOff, C == Fixed ? Xmm1 : x86reg::RDX);
    EXPECT_EQ(F.Params[2].RegOff, x86reg::R8);
    const auto &Scalar = F.Params[C == Fixed ? 1 : 3];
    EXPECT_EQ(Scalar.RegOff, Xmm1);
    EXPECT_GE(Scalar.Id, 0);
    if (C == BothLive)
      EXPECT_GE(F.Params[1].Id, 0);
    EXPECT_EQ(F.FPParamScalarBytes.at(Xmm1), 8u);
  }
}

TEST(CallRegisterEffects, LanesAboveAScalarAreReadAsWideAsItsRegisterIs) {
  // `vaddsd xmm2, xmm1, xmm0` takes the upper half of XMM2 from XMM1, and
  // `vaddss` all above the float.  What reads no more of XMM2 than the sum
  // reads nothing of XMM1, which is no parameter then.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  const auto Xmm = [](unsigned Index, uint16_t Size = 16) {
    return NdVar::reg(x86reg::VectorBase + 64 * Index, Size);
  };
  constexpr GPRFamilyMask Arguments = GPRFamilyMask{0xf}
                                      << kX64VectorFamilyBase;
  struct Case {
    uint8_t Scalar, Read;
    bool Rewritten;
    uint8_t Lanes;
  };
  const Case Cases[] = {{4, 4, false, 0},   {4, 8, false, 8},
                        {4, 16, false, 16}, {8, 8, false, 0},
                        {8, 16, false, 16}, {8, 16, true, 0}};
  for (const Case &C : Cases) {
    SCOPED_TRACE(testing::Message() << unsigned(C.Scalar) << " of "
                                    << unsigned(C.Read) << ' ' << C.Rewritten);
    const uint16_t Above = 16 - C.Scalar;
    const LowFunc Low = makeOneBlockLow(0x1000, "sum", [&](auto Push) {
      if (C.Rewritten)
        Push(NdOp::COPY, Xmm(1), {NdVar::cst(0, 16)});
      Push(NdOp::SUBBYTES, NdVar::tmp(1, Above),
           {Xmm(1), NdVar::cst(C.Scalar, 4)});
      Push(NdOp::SUBBYTES, NdVar::tmp(2, C.Scalar), {Xmm(0), NdVar::cst(0, 4)});
      Push(NdOp::FLOAT_ADD, NdVar::tmp(3, C.Scalar),
           {NdVar::tmp(2, C.Scalar), NdVar::tmp(2, C.Scalar)});
      Push(NdOp::CONCAT, Xmm(2),
           {NdVar::tmp(1, Above), NdVar::tmp(3, C.Scalar)});
      Push(NdOp::INT_ZEXT, Xmm(2, 64), {Xmm(2)});
      Push(NdOp::SUBBYTES, NdVar::tmp(4, C.Read), {Xmm(2), NdVar::cst(0, 4)});
      Push(NdOp::STORE, NdVar(),
           {NdVar::reg(x86reg::RCX, 8), NdVar::tmp(4, C.Read)});
    });
    const LocalRegisterEffect Effect = localRegisterEffect(Img, Low);
    const GPRReadWidths Reads =
        solveCallRegisterEffects({{0x1000, Effect}}, Arguments, Arguments)
            .EntryReads.at(0x1000);
    EXPECT_EQ(Reads[kX64VectorFamilyBase], C.Scalar);
    EXPECT_EQ(Reads[kX64VectorFamilyBase + 1], C.Lanes);
    EXPECT_EQ(Reads[kX64VectorFamilyBase + 2], 0);
  }
}

TEST(CallRegisterEffects, AReturnedParameterIsAsWideAsCallersPassIt) {
  // `movaps xmm0, xmm1; ret` hands back a whole register.  What callers take
  // the function to read of it, where another return shows a scalar, is the
  // parameter's type.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  const NdVar Xmm0 = NdVar::reg(x86reg::VectorBase, 16);
  const NdVar Xmm1 = NdVar::reg(x86reg::VectorBase + 64, 16);
  LowFunc Low = makeOneBlockLow(0x1000, "second", [&](auto Push) {
    Push(NdOp::COPY, Xmm0, {Xmm1});
    Push(NdOp::RETURN, NdVar(), {NdVar::reg(x86reg::RAX, 8)});
  });
  std::map<va_t, GPRReadWidths> Reads;
  for (const uint8_t Listed : {4, 8, 16}) {
    SCOPED_TRACE(unsigned(Listed));
    Reads[0x1000][kX64VectorFamilyBase + 1] = Listed;
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Img);
    Converter.setCallEntryReadGPRs(&Reads);
    const MedFunc Func = Converter.convert(Low, Img.Arch, Img.Format);
    ASSERT_FALSE(Func.Params.empty());
    EXPECT_EQ(Func.Params.back().RegOff, x86reg::VectorBase + 64);
    const auto Scalar = Func.FPParamScalarBytes.find(x86reg::VectorBase + 64);
    EXPECT_EQ(Scalar == Func.FPParamScalarBytes.end() ? 0 : Scalar->second,
              Listed == 16 ? 0 : Listed);
  }
}

TEST(GuardedZeroSelect, ANonzeroSourceDecidesTheBsrSelect) {
  // `test rdi, rdi; je zero; bsr r8, rdi`: on the path where RDI is nonzero,
  // the select bsr lifts to never keeps the old R8.
  const NdVar Rdi = NdVar::reg(x86reg::RDI, 8);
  const NdVar R8 = NdVar::reg(x86reg::R8, 8);
  const NdVar Zf = NdVar::reg(0xCB, 1);
  auto Build = [&](bool OnNonzeroEdge, bool WriteRdiFirst) {
    LowFunc Low;
    Low.Entry = 0x1000;
    Low.Blocks.resize(3);
    for (int I = 0; I < 3; ++I)
      Low.Blocks[I].Id = I;
    Low.Blocks[0].StartAddr = 0x1000;
    Low.Blocks[1].StartAddr = 0x1005;
    Low.Blocks[2].StartAddr = 0x1010;
    auto Push = [](LowBlock &Block, va_t Addr, NdOp Opcode, NdVar Out,
                   std::initializer_list<NdVar> In) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Addr = Addr;
      Op.Output = Out;
      for (const NdVar &V : In)
        Op.addInput(V);
      Block.Ops.push_back(Op);
    };
    Push(Low.Blocks[0], 0x1000, NdOp::INT_AND, NdVar::tmp(0, 8), {Rdi, Rdi});
    Push(Low.Blocks[0], 0x1000, NdOp::INT_EQUAL, Zf,
         {NdVar::tmp(0, 8), NdVar::cst(0, 8)});
    // `je` jumps to the zero block; the fall-through block runs the bsr.
    const va_t ZeroBlock = OnNonzeroEdge ? 0x1010 : 0x1005;
    Push(Low.Blocks[0], 0x1003, NdOp::COND_BR, NdVar(),
         {NdVar::cst(ZeroBlock, 8), Zf});
    Low.Blocks[0].Succs = {1, 2};
    LowBlock &Bsr = Low.Blocks[1];
    if (WriteRdiFirst)
      Push(Bsr, 0x1005, NdOp::COPY, Rdi, {NdVar::cst(0, 8)});
    Push(Bsr, 0x1008, NdOp::INT_EQUAL, NdVar::tmp(0, 1),
         {Rdi, NdVar::cst(0, 8)});
    Push(Bsr, 0x1008, NdOp::LZCOUNT, NdVar::tmp(2, 8), {Rdi});
    Push(Bsr, 0x1008, NdOp::INT_SUB, NdVar::tmp(1, 8),
         {NdVar::cst(63, 8), NdVar::tmp(2, 8)});
    Push(Bsr, 0x1008, NdOp::SELECT, R8,
         {NdVar::tmp(0, 1), R8, NdVar::tmp(1, 8)});
    Push(Bsr, 0x100C, NdOp::RETURN, NdVar(), {R8});
    Push(Low.Blocks[2], 0x1010, NdOp::RETURN, NdVar(), {});
    return Low;
  };
  LowFunc Guarded = Build(/*OnNonzeroEdge=*/true, /*WriteRdiFirst=*/false);
  EXPECT_EQ(foldGuardedZeroSelects(Guarded), 1u);
  const LowOp &Folded = Guarded.Blocks[1].Ops[3];
  EXPECT_EQ(Folded.Opcode, NdOp::COPY);
  ASSERT_EQ(Folded.NumInputs, 1u);
  EXPECT_TRUE(Folded.Inputs[0] == NdVar::tmp(1, 8));
  // Reached where RDI is zero, or after RDI changes, the old R8 stays.
  LowFunc ZeroEdge = Build(/*OnNonzeroEdge=*/false, /*WriteRdiFirst=*/false);
  EXPECT_EQ(foldGuardedZeroSelects(ZeroEdge), 0u);
  LowFunc Rewritten = Build(/*OnNonzeroEdge=*/true, /*WriteRdiFirst=*/true);
  EXPECT_EQ(foldGuardedZeroSelects(Rewritten), 0u);

  // CMP/JAE excludes zero only on the unsigned lower-bound arm. The same
  // inequality inside the successor does not become an exact zero test.
  auto Compared = [&](NdOp Opcode, uint64_t Bound, bool Taken) {
    LowFunc F = Build(!Taken, false);
    auto &Ops = F.Blocks[0].Ops;
    Ops[1].Opcode = Opcode;
    Ops[1].Inputs[0] = Rdi;
    Ops[1].Inputs[1] = NdVar::cst(Bound, 8);
    return F;
  };
  auto Above = Compared(NdOp::INT_LESS, 2, false);
  EXPECT_EQ(foldGuardedZeroSelects(Above), 1u);
  auto Below = Compared(NdOp::INT_LESS, 2, true);
  EXPECT_EQ(foldGuardedZeroSelects(Below), 0u);
  auto IncludesZero = Compared(NdOp::INT_LESS, 0, false);
  EXPECT_EQ(foldGuardedZeroSelects(IncludesZero), 0u);
  auto Signed = Compared(NdOp::INT_SLESS, UINT64_MAX, false);
  EXPECT_EQ(foldGuardedZeroSelects(Signed), 0u);
  // TEST followed by JS or JNS proves a nonzero word only where the
  // sign bit is set. A positive word also rules out zero.
  auto SignTest = [&](bool Taken, bool Invert) {
    LowFunc F = Build(!Taken, false);
    auto &Ops = F.Blocks[0].Ops;
    const NdVar Sign = NdVar::reg(x86reg::SF, 1);
    Ops[1].Opcode = NdOp::INT_SLESS;
    Ops[1].Output = Sign;
    Ops.back().Inputs[1] = Sign;
    if (Invert) {
      const NdVar Condition = NdVar::tmp(0, 1);
      Ops.insert(Ops.end() - 1, LowOp{.Opcode = NdOp::BOOL_NOT,
                                      .Output = Condition,
                                      .Inputs = {Sign},
                                      .NumInputs = 1,
                                      .Addr = 0x1003});
      Ops.back().Inputs[1] = Condition;
    }
    return F;
  };
  for (bool Taken : {false, true}) {
    LowFunc Negative = SignTest(Taken, !Taken);
    EXPECT_EQ(foldGuardedZeroSelects(Negative), 1u);
    LowFunc Nonnegative = SignTest(Taken, Taken);
    EXPECT_EQ(foldGuardedZeroSelects(Nonnegative), 0u);
  }
  auto Positive = Compared(NdOp::INT_SLESS, 0, true);
  auto &Cmp = Positive.Blocks[0].Ops[1];
  std::swap(Cmp.Inputs[0], Cmp.Inputs[1]);
  EXPECT_EQ(foldGuardedZeroSelects(Positive), 1u);
  auto WithZero = Compared(NdOp::INT_SLESS, 1, true);
  EXPECT_EQ(foldGuardedZeroSelects(WithZero), 0u);
  auto Mismatched = SignTest(true, false);
  Mismatched.Blocks[0].Ops[1].Inputs[1] = NdVar::cst(0, 4);
  EXPECT_EQ(foldGuardedZeroSelects(Mismatched), 0u);
  auto SelectBySign = Build(true, false);
  SelectBySign.Blocks[1].Ops.front().Opcode = NdOp::INT_SLESS;
  EXPECT_EQ(foldGuardedZeroSelects(SelectBySign), 0u);
  auto Inexact = Compared(NdOp::INT_LESS, 2, false);
  Inexact.Blocks[1].Ops[0].Opcode = NdOp::INT_LESS;
  Inexact.Blocks[1].Ops[0].Inputs[1] = NdVar::cst(7, 8);
  EXPECT_EQ(foldGuardedZeroSelects(Inexact), 0u);
  auto Clobbered = Compared(NdOp::INT_LESS, 2, false);
  LowOp Partial;
  Partial.Opcode = NdOp::COPY;
  Partial.Output = NdVar::reg(x86reg::RDI, 1);
  Partial.addInput(NdVar::cst(0, 1));
  auto &BeforeBranch = Clobbered.Blocks[0].Ops;
  BeforeBranch.insert(BeforeBranch.end() - 1, Partial);
  EXPECT_EQ(foldGuardedZeroSelects(Clobbered), 0u);

  // A scan through memory must read the exact word just spilled, with
  // ordinary frame addressing and no unobserved store or call between.
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  const auto SP = NdVar::reg(x86reg::RSP, 8);
  const auto Word = NdVar::tmp(32, 8);
  auto Spill = Compared(NdOp::INT_LESS, 2, false);
  auto &Scan = Spill.Blocks[1].Ops;
  Scan[0].Inputs[0] = Scan[1].Inputs[0] = Word;
  Scan.insert(Scan.begin(), {LowOp{.Opcode = NdOp::INT_SUB,
                                   .Output = SP,
                                   .Inputs = {SP, NdVar::scalar(8, 8)},
                                   .NumInputs = 2,
                                   .Addr = 0x1005},
                             LowOp{.Opcode = NdOp::STORE,
                                   .Inputs = {SP, Rdi},
                                   .NumInputs = 2,
                                   .Addr = 0x1006},
                             LowOp{.Opcode = NdOp::LOAD,
                                   .Output = Word,
                                   .Inputs = {SP},
                                   .NumInputs = 1,
                                   .Addr = 0x1008}});
  EXPECT_EQ(foldGuardedZeroSelects(Spill), 0u);
  auto ChangedSpill = [&](auto Change) {
    auto Other = Spill;
    Change(Other.Blocks[1].Ops);
    EXPECT_EQ(foldGuardedZeroSelects(Other, &Image), 0u);
  };
  ChangedSpill([&](auto &Ops) { Ops[1].Inputs[1] = R8; });
  ChangedSpill([](auto &Ops) { Ops[1].Inputs[1].Size = 4; });
  ChangedSpill(
      [](auto &Ops) { Ops[2].MemoryOrdering = NdMemoryOrdering::Acquire; });
  ChangedSpill([](auto &Ops) {
    Ops[1].MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  });
  ChangedSpill([](auto &Ops) {
    Ops.insert(Ops.begin() + 2, LowOp{.Opcode = NdOp::CALL,
                                      .Inputs = {NdVar::cst(0x2000, 8)},
                                      .NumInputs = 1,
                                      .Addr = 0x1007});
  });
  ChangedSpill([&](auto &Ops) {
    Ops.insert(Ops.begin() + 2, LowOp{.Opcode = NdOp::STORE,
                                      .Inputs = {SP, R8},
                                      .NumInputs = 2,
                                      .Addr = 0x1007});
  });
  EXPECT_EQ(foldGuardedZeroSelects(Spill, &Image), 1u);

  // A loop checks the initial count on one edge and its current value on
  // the back edge. A test on just one of those edges is insufficient.
  auto Loop = [&](bool EnterNonzero, bool RepeatNonzero) {
    LowFunc F = Build(EnterNonzero, false);
    auto &B = F.Blocks[1];
    B.Ops.pop_back();
    LowOp Decrement;
    Decrement.Addr = 0x100C;
    Decrement.Opcode = NdOp::INT_SUB;
    Decrement.Output = Rdi;
    Decrement.addInput(Rdi);
    Decrement.addInput(NdVar::cst(1, 8));
    B.Ops.push_back(Decrement);
    LowOp Test = F.Blocks[0].Ops[1];
    Test.Addr = Decrement.Addr;
    Test.Inputs[0] = Rdi;
    B.Ops.push_back(Test);
    LowOp Edge = F.Blocks[0].Ops.back();
    Edge.Addr = 0x100E;
    Edge.Inputs[0] = NdVar::cst(RepeatNonzero ? 0x1010 : 0x1005, 8);
    B.Ops.push_back(Edge);
    B.Succs = {1, 2};
    return F;
  };
  for (bool Enter : {true, false})
    for (bool Repeat : {true, false}) {
      auto F = Loop(Enter, Repeat);
      EXPECT_EQ(foldGuardedZeroSelects(F), unsigned(Enter && Repeat));
    }
  auto Exceptional = Loop(true, true);
  Exceptional.Blocks[1].ExceptionalPreds.emplace_back();
  EXPECT_EQ(foldGuardedZeroSelects(Exceptional), 0u);
  auto Entry = Loop(true, true);
  Entry.Entry = Entry.Blocks[1].StartAddr;
  EXPECT_EQ(foldGuardedZeroSelects(Entry), 0u);

  // The first test can be on the original count rather than its copy.
  // A partial write to either one in between invalidates that proof.
  const NdVar Rdx = NdVar::reg(x86reg::RDX, 8);
  auto Copied = Loop(true, true);
  auto &Head = Copied.Blocks.front();
  Head.Ops.front().Inputs[0] = Head.Ops.front().Inputs[1] = Rdx;
  LowOp Save;
  Save.Addr = 0x1000;
  Save.Opcode = NdOp::COPY;
  Save.Output = Rdi;
  Save.addInput(Rdx);
  Head.Ops.insert(Head.Ops.begin(), Save);
  for (auto Register : {Rdi, Rdx}) {
    auto Changed = Copied;
    auto &Ops = Changed.Blocks.front().Ops;
    LowOp Write = Save;
    Write.Output = NdVar::reg(Register.Offset + 1, 1);
    Write.Inputs[0] = NdVar::cst(0, 1);
    Ops.insert(Ops.begin() + 1, Write);
    EXPECT_EQ(foldGuardedZeroSelects(Changed), 0u);
  }
  EXPECT_EQ(foldGuardedZeroSelects(Copied), 1u);
}

TEST(CallRegisterEffects, BoundsTheIncomingStackSlotsABodyReads) {
  const BinaryImage Img = win64Image();
  // [rsp+40h] after `sub rsp, 18h` is the first stack argument.
  const LocalRegisterEffect Fifth =
      localRegisterEffect(Img, stackLoad(0x1000, 0x40));
  EXPECT_FALSE(Fifth.UnknownStackReads);
  EXPECT_EQ(Fifth.StackArgs, 5);
  // The home area holds register arguments, not stack arguments.
  const LocalRegisterEffect Home =
      localRegisterEffect(Img, stackLoad(0x1000, 0x20));
  EXPECT_FALSE(Home.UnknownStackReads);
  EXPECT_EQ(Home.StackArgs, 0);

  // An atomic update reads its slot as a load does.
  const LowFunc Atomic = makeOneBlockLow(0x1000, "atomic", [&](auto Push) {
    Push(NdOp::INT_SUB, Rsp, {Rsp, NdVar::cst(0x18, 8)});
    Push(NdOp::INT_ADD, NdVar::tmp(1, 8), {Rsp, NdVar::cst(0x40, 8)});
    Push(NdOp::ATOMIC_ADD, NdVar::reg(x86reg::RAX, 8),
         {NdVar::tmp(1, 8), NdVar::cst(1, 8)});
  });
  EXPECT_EQ(localRegisterEffect(Img, Atomic).StackArgs, 5);

  // A pointer into the incoming arguments handed to a call may be read there.
  const LowFunc Escaping = makeOneBlockLow(0x1000, "escape", [&](auto Push) {
    Push(NdOp::INT_SUB, Rsp, {Rsp, NdVar::cst(0x18, 8)});
    Push(NdOp::INT_ADD, NdVar::reg(x86reg::RCX, 8), {Rsp, NdVar::cst(0x48, 8)});
    Push(NdOp::CALL, NdVar{}, {NdVar::cst(0x2000, 8)});
  });
  EXPECT_TRUE(localRegisterEffect(Img, Escaping).UnknownStackReads);

  // An aligned stack pointer no longer has a known offset from entry.
  const LowFunc Aligned = makeOneBlockLow(0x1000, "aligned", [&](auto Push) {
    Push(NdOp::INT_AND, Rsp, {Rsp, NdVar::cst(~uint64_t{15}, 8)});
    Push(NdOp::COPY, NdVar::tmp(1, 8), {Rsp});
    Push(NdOp::INT_ADD, NdVar::tmp(1, 8),
         {NdVar::tmp(1, 8), NdVar::cst(0x30, 8)});
    Push(NdOp::LOAD, NdVar::reg(x86reg::RAX, 8), {NdVar::tmp(1, 8)});
  });
  EXPECT_TRUE(localRegisterEffect(Img, Aligned).UnknownStackReads);
}

TEST(CallRegisterEffects, TailCallAtEntryStackPassesTheStackArguments) {
  const BinaryImage Img = win64Image();
  const GPRFamilyMask Args =
      (1u << (x86reg::RCX / 8)) | (1u << (x86reg::RDX / 8)) |
      (1u << (x86reg::R8 / 8)) | (1u << (x86reg::R9 / 8));
  // The target reads the second stack argument ([rsp+30h] at its entry,
  // [rsp+48h] after its own `sub rsp, 18h`).
  const LocalRegisterEffect Target =
      localRegisterEffect(Img, stackLoad(0x2000, 0x48));
  ASSERT_EQ(Target.StackArgs, 6);
  auto Forwarder = [&](bool MovesStack) {
    return localRegisterEffect(
        Img, makeOneBlockLow(0x1000, "forward", [&](auto Push) {
          if (MovesStack)
            Push(NdOp::INT_SUB, Rsp, {Rsp, NdVar::cst(8, 8)});
          Push(NdOp::BRANCH, NdVar{}, {NdVar::cst(0x2000, 8)});
        }));
  };
  const auto Passed = solveCallRegisterEffects(
      {{0x1000, Forwarder(false)}, {0x2000, Target}}, Args, Args);
  ASSERT_TRUE(Passed.EntryStackArgs.count(0x1000));
  EXPECT_EQ(Passed.EntryStackArgs.at(0x1000), 6);
  // Past a push the target's slots are no longer this function's.
  const auto Moved = solveCallRegisterEffects(
      {{0x1000, Forwarder(true)}, {0x2000, Target}}, Args, Args);
  EXPECT_FALSE(Moved.EntryStackArgs.count(0x1000));
  EXPECT_TRUE(Moved.EntryStackArgs.count(0x2000));
}

TEST(LowToMedCallReturnFP, PromotedResultRetiresItsImplicitClobber) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  for (NdOp Second : {NdOp::CALL, NdOp::INDIR_CALL})
    for (bool Successor : {false, true})
      for (bool Preserving : {false, true}) {
        SCOPED_TRACE(testing::Message() << unsigned(Second) << ':' << Successor
                                        << ':' << Preserving);
        const auto Med = convertTwoCallFPFlow(Second, Successor, Preserving);
        unsigned Promoted = 0;
        for (const auto *Call : callOps(Med)) {
          if (Call->Output.Kind != MedVar::Reg ||
              Call->Output.RegOff != TRI.FPReturnReg)
            continue;
          ++Promoted;
          EXPECT_FALSE(std::any_of(
              Med.CallClobbers.begin(), Med.CallClobbers.end(),
              [&](const auto &Clobber) {
                return Clobber.CallSiteId == Call->CallSiteId &&
                       Clobber.Value.Kind == MedVar::Reg &&
                       Clobber.Value.RegOff == Call->Output.RegOff &&
                       Clobber.Value.Size == Call->Output.Size;
              }));
        }
        EXPECT_GE(Promoted, 1u);
        EXPECT_TRUE(verifyMedFunc(Med, "single-fp-call-result-identity"));
      }
}

TEST(LowToMedCallReturnFP, LocalReadsAndJoinInputsShareTheBoundResult) {
  for (const auto &[Architecture, Format] :
       {std::pair{Arch::X64, BinaryFormat::COFF},
        std::pair{Arch::X64, BinaryFormat::ELF},
        std::pair{Arch::X64, BinaryFormat::MachO},
        std::pair{Arch::AArch64, BinaryFormat::ELF},
        std::pair{Arch::AArch64, BinaryFormat::MachO}})
    for (bool BoundOutput : {false, true}) {
      SCOPED_TRACE(testing::Message()
                   << unsigned(Architecture) << ':' << unsigned(Format) << ':'
                   << BoundOutput);
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto FP = NdVar::reg(TRI.FPReturnReg, 16);
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "fp_result_join";
      Low.Blocks.resize(4);
      for (int I = 0; I < 4; ++I) {
        Low.Blocks[I].Id = I;
        Low.Blocks[I].StartAddr = Low.Entry + 0x10 * I;
        Low.Blocks[I].EndAddr = Low.Entry + 0x10 * I + 0xF;
      }
      Low.Blocks[0].Succs = {1, 2};
      Low.Blocks[1].Preds = Low.Blocks[2].Preds = {0};
      Low.Blocks[1].Succs = Low.Blocks[2].Succs = {3};
      Low.Blocks[3].Preds = {1, 2};
      auto Append = [&](unsigned Block, NdOp Opcode, NdVar Out,
                        std::initializer_list<NdVar> Inputs) {
        auto &B = Low.Blocks[Block];
        LowOp Op;
        Op.Opcode = Opcode;
        Op.Addr = B.StartAddr + B.Ops.size();
        Op.Output = Out;
        for (const auto &In : Inputs)
          Op.addInput(In);
        B.Ops.push_back(Op);
      };
      Append(0, NdOp::CALL, BoundOutput ? FP : NdVar::reg(TRI.IntReturnReg, 8),
             {NdVar::cst(0x2000, 8)});
      Append(0, NdOp::STORE, {}, {NdVar::cst(0x5000, 8), FP});
      Append(0, NdOp::COND_BR, {},
             {NdVar::cst(0x1010, 8),
              NdVar::reg(TRI.integerParamRegs(Format).front(), 8)});
      Append(1, NdOp::COPY, FP, {NdVar::cst(0, 16)});
      Append(1, NdOp::BRANCH, {}, {NdVar::cst(0x1030, 8)});
      Append(2, NdOp::CALL, NdVar::reg(TRI.IntReturnReg, 8),
             {NdVar::cst(0x3000, 8)});
      Append(2, NdOp::BRANCH, {}, {NdVar::cst(0x1030, 8)});
      Append(3, NdOp::STORE, {}, {NdVar::cst(0x5010, 8), FP});
      Append(3, NdOp::RETURN, {}, {NdVar::cst(0, 8)});
      const std::set<va_t> Probes{0x3000};
      LowToMedConverter Converter;
      Converter.setStackProbeSlots(&Probes);
      const auto Med = Converter.convert(Low, Architecture, Format);
      const auto Calls = callOps(Med);
      ASSERT_EQ(Calls.size(), 2u);
      ASSERT_EQ(Calls[0]->Output.Kind, MedVar::Reg);
      ASSERT_EQ(Calls[0]->Output.RegOff, TRI.FPReturnReg);
      const auto &Result = Calls[0]->Output;
      EXPECT_FALSE(std::any_of(Med.CallClobbers.begin(), Med.CallClobbers.end(),
                               [&](const auto &Clobber) {
                                 return Clobber.CallSiteId ==
                                            Calls[0]->CallSiteId &&
                                        Clobber.Value.Kind == MedVar::Reg &&
                                        Clobber.Value.RegOff == Result.RegOff &&
                                        Clobber.Value.Size == Result.Size;
                               }));
      bool JoinedResult = false;
      for (const auto &Block : Med.Blocks)
        for (const auto &Phi : Block.Phis)
          for (const auto &[Pred, Incoming] : Phi.Args)
            JoinedResult |= Incoming == Result;
      EXPECT_TRUE(JoinedResult);
      EXPECT_TRUE(verifyMedFunc(Med, "joined-fp-call-result-identity"));
    }
}
