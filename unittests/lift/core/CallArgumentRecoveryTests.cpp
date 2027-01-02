//===- CallArgumentRecoveryTests.cpp - Physical call argument slots -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Indirect calls, tail transfers and open variadic argument lists share
/// the target's physical argument layout, independently of pointer width.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/loader/AArch64LinuxKernel.h"

#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {
constexpr va_t Entry = 0x1000;
constexpr va_t Callee = 0x2000;
constexpr va_t Slot = 0x3000;
constexpr Arch Architectures[] = {
    Arch::X86,         Arch::X64,      Arch::AArch64,
    Arch::MIPS32,      Arch::MIPS32EL, Arch::MIPS64N32,
    Arch::MIPS64N32EL, Arch::MIPS64,   Arch::MIPS64EL};

MedVar reg(int Id, uint64_t Register, uint16_t Bytes, Arch A) {
  MedVar Value;
  Value.Kind = MedVar::Reg;
  Value.Id = Id;
  Value.SSAVer = 1;
  Value.RegOff = Register;
  Value.Size = Bytes;
  Value.TheArch = A;
  return Value;
}

MedOp operation(NdOp Opcode, MedVar Output,
                std::initializer_list<MedVar> Inputs) {
  MedOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  Op.Addr = Entry;
  for (const auto &Input : Inputs)
    Op.addInput(Input);
  return Op;
}

BinaryImage image(Arch A) {
  BinaryImage Image;
  Image.Arch = A;
  Image.Format = BinaryFormat::ELF;
  Image.Bits =
      getTargetRegInfo(A).PointerSize == 4 ? Bitness::Bits32 : Bitness::Bits64;
  return Image;
}

unsigned registerCount(Arch A, BinaryFormat Format = BinaryFormat::ELF) {
  return A == Arch::X86 ? 0
                        : getTargetRegInfo(A)
                              .integerArgumentLayout(Format)
                              .Registers.size();
}

MedFunc callWithSetup(Arch A, unsigned StackArguments, bool Indirect, bool Tail,
                      BinaryFormat Format = BinaryFormat::ELF) {
  const auto &TRI = getTargetRegInfo(A);
  const auto Layout = TRI.integerArgumentLayout(Format);
  const unsigned Registers = registerCount(A, Format);
  MedFunc Function;
  Function.Entry = Entry;
  Function.Blocks.emplace_back();
  auto &Block = Function.Blocks.back();
  Block.Id = 0;
  Block.StartAddr = Entry;
  for (unsigned I = 0; I < Registers; ++I)
    Block.Ops.push_back(
        operation(NdOp::COPY, reg(I, Layout.Registers[I], Layout.SlotBytes, A),
                  {MedVar::makeConst(41 + I, Layout.SlotBytes)}));
  auto SP = reg(100, TRI.StackPointer, TRI.addressRegisterBytes(), A);
  SP.SSAVer = 0;
  for (unsigned I = 0; I < StackArguments; ++I) {
    auto Address = reg(101 + I, 0, TRI.addressRegisterBytes(), A);
    Address.Kind = MedVar::Temp;
    Block.Ops.push_back(
        operation(NdOp::INT_ADD, Address,
                  {SP, MedVar::makeConst((Tail ? Layout.EntryStackBase
                                               : Layout.CallStackBase) +
                                             I * Layout.SlotBytes,
                                         SP.Size)}));
    Block.Ops.push_back(operation(
        NdOp::STORE, {},
        {Address, MedVar::makeConst(41 + Registers + I, Layout.SlotBytes)}));
  }
  auto Call =
      operation(Indirect ? NdOp::INDIR_CALL : NdOp::CALL, {},
                {MedVar::makeConst(Indirect ? Slot : Callee, TRI.PointerSize)});
  Call.IsTailCall = Tail;
  Block.Ops.push_back(Call);
  if (Tail)
    Block.Ops.push_back(operation(NdOp::RETURN, {}, {}));
  return Function;
}

TEST(CallArgumentRecovery, Win64DestructorsKeepTheirReachingReceiver) {
  constexpr uint64_t Object = 0x14000a040;
  const auto Check = [&](const char *Symbol, bool SetsReceiver,
                         bool ReadsReceiver, std::optional<uint64_t> Expected) {
    SCOPED_TRACE(Symbol);
    SCOPED_TRACE(SetsReceiver);
    SCOPED_TRACE(ReadsReceiver);
    BinaryImage Image = image(Arch::X64);
    Image.Format = BinaryFormat::COFF;
    std::map<va_t, std::string> Names{{Callee, Symbol}};
    const auto &TRI = getTargetRegInfo(Image.Arch);
    auto RCX = reg(1, TRI.integerParamRegs(Image.Format).front(),
                   TRI.PointerSize, Image.Arch);
    auto Value = MedVar::makeConst(Object, TRI.PointerSize);
    MedFunc Function;
    Function.Name = "caller";
    Function.Entry = Entry;
    Function.CC = CallingConv::Win64;
    auto &Block = Function.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Entry;
    if (SetsReceiver)
      Block.Ops.push_back(operation(NdOp::COPY, RCX, {Value}));
    auto Call =
        operation(NdOp::CALL, {}, {MedVar::makeConst(Callee, TRI.PointerSize)});
    Call.CalleeRegisterArgs = ReadsReceiver ? 1 : 0;
    Call.CalleeStackArgs = 0;
    if (ReadsReceiver)
      Call.addInput(Value);
    Block.Ops.push_back(std::move(Call));
    Block.Ops.push_back(operation(NdOp::RETURN, {}, {}));
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Image);
    Converter.setFuncNames(&Names);
    const HighFunc High = Converter.convert(Function, Image.Arch);
    ExprPtr Called;
    walkStmts(High.Body, [&](const HighStmt &Statement) {
      if (Statement.CallExpr && Statement.CallExpr->CallAddr == Callee)
        Called = Statement.CallExpr;
    });
    ASSERT_TRUE(Called);
    ASSERT_EQ(Called->Operands.size(), Expected ? 1u : 0u);
    if (Expected) {
      ASSERT_EQ(Called->Operands.front()->Kind, ExprKind::Const);
      EXPECT_EQ(Called->Operands.front()->ConstVal, *Expected);
    }
  };
  Check("??1Cleanup@@QEAA@XZ", true, false, Object);
  Check("??1Cleanup@@QEAA@XZ", false, false, 0);
  Check("??1Cleanup@@QEAA@XZ", false, true, Object);
  Check("plain", true, false, std::nullopt);
}

TEST(CallArgumentRecovery, IndirectCallsRetainEveryPhysicalSlot) {
  for (const Arch A : Architectures)
    for (bool Tail : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(Tail);
      auto Image = image(A);
      auto Function = callWithSetup(A, 2, true, Tail);
      recoverCallAbi(Function, A, {}, &Image);
      ASSERT_EQ(Function.CallInfos.size(), 1u);
      const auto &Call = Function.CallInfos.front();
      const auto Layout =
          getTargetRegInfo(A).integerArgumentLayout(Image.Format);
      EXPECT_EQ(Call.Args.size(), registerCount(A) + 2);
      if (Call.Args.size() != registerCount(A) + 2)
        continue;
      for (unsigned I = 0; I < Call.Args.size(); ++I) {
        ASSERT_TRUE(Call.Args[I].isConst());
        EXPECT_EQ(Call.Args[I].ConstVal, 41 + I);
        EXPECT_EQ(Call.Args[I].Size, Layout.SlotBytes);
      }
      if (!Call.StackArgumentOffsets.empty())
        EXPECT_EQ(Call.StackArgumentOffsets,
                  (std::vector<int64_t>{0, Layout.SlotBytes}));
    }
}

TEST(CallArgumentRecovery, AAPCS64RequiresEveryOutputWordByAddress) {
  enum Case {
    Pair,
    Three,
    Partial,
    Duplicate,
    Narrow,
    Unaligned,
    Full,
    Fixed,
    Darwin,
    Windows,
    RawFallback,
    LinuxImage,
    LinuxDarwin,
    EFI,
    OutsideEFI
  };
  constexpr Arch A = Arch::AArch64;
  const auto &TRI = getTargetRegInfo(A);
  for (Case C :
       {Pair, Three, Partial, Duplicate, Narrow, Unaligned, Full, Fixed, Darwin,
        Windows, RawFallback, LinuxImage, LinuxDarwin, EFI, OutsideEFI}) {
    SCOPED_TRACE(C);
    auto Image = image(A);
    if (C == Darwin)
      Image.Format = BinaryFormat::MachO;
    if (C == Windows || C == EFI || C == OutsideEFI)
      Image.Format = BinaryFormat::COFF;
    if (C == EFI || C == OutsideEFI) {
      auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
      Kernel->EFIStubGap = {Entry - 4, C == EFI ? Entry + 4 : Entry};
      Image.AArch64LinuxKernel = Kernel;
    }
    if (C == RawFallback || C == LinuxImage || C == LinuxDarwin) {
      Image.Format = BinaryFormat::Raw;
      Image.ConventionFormat =
          C == LinuxDarwin ? BinaryFormat::MachO : BinaryFormat::ELF;
      if (C != RawFallback)
        Image.AArch64LinuxKernel =
            std::make_shared<AArch64LinuxKernelMetadata>();
    }
    const auto Layout = TRI.integerArgumentLayout(Image.abiFormat());
    const unsigned Words = C == Three ? 3 : 2;
    const unsigned Prefix = C == Full ? registerCount(A) : Words + 2;
    MedFunc F;
    F.Entry = Entry;
    F.FrameSize = 48;
    F.CompleteLiftCoverage = true;
    auto &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = Entry;
    auto SP = reg(100, TRI.StackPointer, 8, A);
    auto Incoming = SP;
    Incoming.SSAVer = 0;
    B.Ops.push_back(operation(NdOp::INT_SUB, SP,
                              {Incoming, MedVar::makeConst(F.FrameSize, 8)}));
    for (unsigned I = 0; I < Prefix; ++I) {
      auto R = reg(I, Layout.Registers[I], 8, A);
      if (I < 2 || I >= 2 + Words) {
        B.Ops.push_back(
            operation(NdOp::COPY, R, {MedVar::makeConst(41 + I, 8)}));
        continue;
      }
      // Reversing the addresses must not turn separate objects into a
      // single array. Neither a repeated address nor a nearby one suffices.
      unsigned Offset = 8 * (Words + 1 - I);
      if (I == 3 && (C == Partial || C == Duplicate))
        Offset = C == Partial ? 16 : 8;
      B.Ops.push_back(
          operation(NdOp::INT_ADD, R, {SP, MedVar::makeConst(Offset, 8)}));
    }
    for (unsigned I = 0; I < Words; ++I) {
      auto Address = reg(101 + I, 0, 8, A);
      Address.Kind = MedVar::Temp;
      const unsigned Offset = 8 * I + (C == Unaligned && I == 1);
      B.Ops.push_back(operation(NdOp::INT_ADD, Address,
                                {SP, MedVar::makeConst(Offset, 8)}));
      const unsigned Width = C == Narrow && I == 1 ? 4 : 8;
      B.Ops.push_back(operation(NdOp::STORE, {},
                                {Address, MedVar::makeConst(51 + I, Width)}));
    }
    auto Call = operation(NdOp::INDIR_CALL, {}, {MedVar::makeConst(Slot, 8)});
    if (C == Fixed)
      Call.CalleeStackArgs = registerCount(A) + Words;
    B.Ops.push_back(Call);
    recoverCallAbi(F, A, {}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Info = F.CallInfos.front();
    ASSERT_TRUE(Info.IsIndirect);
    if (C == Pair || C == Three || C == LinuxImage || C == EFI) {
      EXPECT_EQ(Info.Args.size(), Prefix);
      EXPECT_TRUE(Info.StackArgumentOffsets.empty());
    } else {
      ASSERT_GE(Info.Args.size(), Prefix + Words);
      EXPECT_EQ(Info.Args[Info.Args.size() - 2].ConstVal, 51u);
      EXPECT_EQ(Info.Args.back().ConstVal, 52u);
    }
  }
}

TEST(CallArgumentRecovery, TailForwardersKeepTheWholeStackCarrier) {
  for (const Arch A : Architectures) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    auto Image = image(A);
    auto Function = callWithSetup(A, 0, false, true);
    std::map<va_t, int> Registers{{Callee, registerCount(A)}};
    std::map<va_t, int> Total{{Callee, registerCount(A) + 2}};
    recoverCallAbi(Function, A, {}, &Image, &Registers, &Total);
    ASSERT_EQ(Function.CallInfos.size(), 1u);
    const auto &Call = Function.CallInfos.front();
    EXPECT_EQ(Call.Args.size(), registerCount(A) + 2);
    if (Call.Args.size() != registerCount(A) + 2)
      continue;
    const auto Layout = getTargetRegInfo(A).integerArgumentLayout(Image.Format);
    for (unsigned I = registerCount(A); I < Call.Args.size(); ++I) {
      EXPECT_EQ(Call.Args[I].Kind, MedVar::Param);
      EXPECT_EQ(Call.Args[I].Size, Layout.SlotBytes);
    }
    ASSERT_EQ(Function.Params.size(), 2u);
    for (const auto &Parameter : Function.Params)
      EXPECT_EQ(Parameter.Size, Layout.SlotBytes);
  }
}

TEST(CallArgumentRecovery, VariadicPointersDoNotTurnAnOpenArityIntoInputs) {
  for (const Arch A : Architectures)
    for (bool Indirect : {false, true})
      for (bool Tail : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(Indirect);
        SCOPED_TRACE(Tail);
        auto Image = image(A);
        auto Function = callWithSetup(A, 2, Indirect, Tail);
        std::map<va_t, int> Registers{{Callee, A == Arch::X86 ? 0 : 2}};
        // This is the pipeline's open recovery bound, not a parameter count.
        std::map<va_t, int> Total{{Callee, limits::kMaxCallArgs}};
        std::map<va_t, bool> Variadic{{Callee, true}};
        const std::map<va_t, PointerVariableCallee> Pointers{
            {Slot, {"", Callee}}};
        recoverCallAbi(Function, A, {}, &Image, &Registers, &Total, nullptr,
                       nullptr, nullptr, nullptr, &Variadic, nullptr, nullptr,
                       nullptr, nullptr, &Pointers);
        ASSERT_EQ(Function.CallInfos.size(), 1u);
        const auto &Call = Function.CallInfos.front();
        EXPECT_EQ(Call.IsIndirect, Indirect);
        EXPECT_EQ(Function.Blocks.front().Ops[Call.OpIdx].Opcode,
                  Indirect ? NdOp::INDIR_CALL : NdOp::CALL);
        EXPECT_EQ(Call.Args.size(), registerCount(A) + 2);
        if (Call.Args.size() != registerCount(A) + 2)
          continue;
        for (unsigned I = 0; I < Call.Args.size(); ++I) {
          ASSERT_TRUE(Call.Args[I].isConst());
          EXPECT_EQ(Call.Args[I].ConstVal, 41 + I);
        }
        EXPECT_TRUE(Function.Params.empty());
        if (A != Arch::X86)
          EXPECT_EQ(Call.VarArgFixedCount, 2);
      }
}

TEST(CallArgumentRecovery, MutablePointerSetupDoesNotDeclareNamedArguments) {
  constexpr Arch A = Arch::AArch64;
  for (bool Open : {false, true}) {
    SCOPED_TRACE(Open);
    auto Image = image(A);
    auto F = callWithSetup(A, 0, true, false);
    auto &Ops = F.Blocks.front().Ops;
    Ops.erase(Ops.begin() + 4, Ops.begin() + registerCount(A));
    std::map<va_t, int> Registers{{Callee, 2}};
    std::map<va_t, int> Total{{Callee, Open ? limits::kMaxCallArgs : 2}};
    std::map<va_t, bool> Variadic{{Callee, Open}};
    const std::map<va_t, PointerVariableCallee> Pointers{{Slot, {"", Callee}}};
    recoverCallAbi(F, A, {}, &Image, &Registers, &Total, nullptr, nullptr,
                   nullptr, nullptr, &Variadic, nullptr, nullptr, nullptr,
                   nullptr, &Pointers);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Call = F.CallInfos.front();
    EXPECT_TRUE(Call.IsIndirect);
    EXPECT_FALSE(Call.ArgumentsFromPrototype);
    EXPECT_FALSE(Call.SourceCalleeType);
    EXPECT_EQ(Call.VarArgFixedCount, Open ? 2 : -1);
    ASSERT_EQ(Call.Args.size(), 4u);
    for (unsigned I = 0; I < 4; ++I) {
      ASSERT_TRUE(Call.Args[I].isConst());
      EXPECT_EQ(Call.Args[I].ConstVal, 41 + I);
    }
  }
}

TEST(CallArgumentRecovery, OnlyWhatTheCalleeTakesCountsAsItsStackArguments) {
  // The words a caller stores above its stack pointer are arguments of a
  // routine that is known to take as many. Another one, or a variadic one,
  // may leave a word of them that is a local of the caller's.
  enum Knows { Nothing, Both, One, More, Open, Pointee, OneOfSome };
  for (const Arch A : Architectures)
    for (const Knows What :
         {Nothing, Both, One, More, Open, Pointee, OneOfSome}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(What));
      const bool Indirect = What >= Pointee;
      auto Image = image(A);
      auto Function = callWithSetup(A, 2, Indirect, false);
      const int Named = static_cast<int>(registerCount(A));
      std::map<va_t, int> Registers, Total;
      std::map<va_t, bool> Variadic;
      if (What != Nothing) {
        Registers[Callee] = Named;
        Total[Callee] = What == Open   ? limits::kMaxCallArgs
                        : What == One  ? Named + 1
                        : What == More ? Named + 3
                                       : Named + 2;
        Variadic[Callee] = What == Open;
      }
      std::map<va_t, PointerVariableCallee> Pointers;
      if (Indirect) {
        Pointers[Slot] = {"", Callee};
        Segment Holds;
        Holds.VA = Slot;
        Holds.Size = 0x1000;
        Holds.Flags = SegmentFlags::Readable;
        // A variable the program can write may hold another routine.
        if (What == OneOfSome)
          Holds.Flags = Holds.Flags | SegmentFlags::Writable;
        Image.Segments.push_back(Holds);
      }
      recoverCallAbi(Function, A, {}, &Image, &Registers, &Total, nullptr,
                     nullptr, nullptr, nullptr, &Variadic, nullptr, nullptr,
                     nullptr, nullptr, &Pointers);
      ASSERT_EQ(Function.CallInfos.size(), 1u);
      const auto &Call = Function.CallInfos.front();
      // Of a routine that takes one the call may leave the second word out.
      const bool LeavesOut = What == One && Call.Args.size() == Named + 1u;
      EXPECT_GE(Call.Args.size(), Named + (LeavesOut ? 1u : 2u));
      EXPECT_EQ(Call.StackArgumentsCounted,
                LeavesOut || What == Both || What == More || What == Pointee);
    }
}

TEST(CallArgumentRecovery, Win64ImportSetupDoesNotDeclareAnArity) {
  constexpr auto A = Arch::X64;
  auto Image = image(A);
  Image.Format = BinaryFormat::COFF;
  auto &Import = Image.Imports.emplace_back();
  Import.Name = "take_record";
  Import.IATAddr = Slot;
  auto &Stub = Image.Segments.emplace_back();
  Stub.VA = Callee;
  Stub.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Stub.Data.resize(16);
  Stub.Size = Stub.FileSz = Stub.Data.size();
  Image.ImportStubIndices.emplace(Callee, 0);
  ASSERT_EQ(Image.findImportStubAt(Callee), &Import);
  const auto Layout = getTargetRegInfo(A).integerArgumentLayout(Image.Format);
  for (const unsigned Words : {1u, 3u}) {
    SCOPED_TRACE(Words);
    auto Function = callWithSetup(A, Words, false, false, Image.Format);
    Function.CC = CallingConv::Win64;
    recoverCallAbi(Function, A, {}, &Image);
    ASSERT_EQ(Function.CallInfos.size(), 1u);
    const auto &Call = Function.CallInfos.front();
    EXPECT_FALSE(Call.ArgumentsFromPrototype);
    EXPECT_FALSE(Call.StackArgumentsCounted);
    ASSERT_EQ(Call.Args.size(), Layout.Registers.size() + Words);
    ASSERT_EQ(Call.StackArgumentOffsets.size(), Words);
    EXPECT_EQ(Call.StackArgumentSlotBytes, Layout.SlotBytes);
    for (unsigned I = 0; I < Words; ++I)
      EXPECT_EQ(Call.StackArgumentOffsets[I], I * Layout.SlotBytes);
  }
}

TEST(CallArgumentRecovery,
     BoundRegisterOperandsDoNotWidenAVariadicDeclaration) {
  constexpr auto A = Arch::X64;
  auto Image = image(A);
  const auto Layout = getTargetRegInfo(A).integerArgumentLayout(Image.Format);
  auto Function = callWithSetup(A, 0, true, false);
  auto &Site = Function.Blocks.front().Ops.back();
  Site.CalleeRegisterArgs = Layout.Registers.size();
  Site.CalleeStackArgs = 0;
  Site.CalleeVectorArgs = 0;
  for (unsigned I = 0; I != Layout.Registers.size(); ++I)
    Site.addInput(MedVar::makeConst(41 + I, Layout.SlotBytes));
  std::map<va_t, int> Registers{{Callee, 2}};
  std::map<va_t, int> Total{{Callee, limits::kMaxCallArgs}};
  std::map<va_t, bool> Variadic{{Callee, true}};
  const std::map<va_t, PointerVariableCallee> Pointers{{Slot, {"", Callee}}};
  recoverCallAbi(Function, A, {}, &Image, &Registers, &Total, nullptr, nullptr,
                 nullptr, nullptr, &Variadic, nullptr, nullptr, nullptr,
                 nullptr, &Pointers);
  ASSERT_EQ(Function.CallInfos.size(), 1u);
  const auto &Call = Function.CallInfos.front();
  EXPECT_TRUE(Call.IsIndirect);
  EXPECT_FALSE(Call.ArgumentsFromPrototype);
  EXPECT_EQ(Call.VarArgFixedCount, 2);
  ASSERT_EQ(Call.Args.size(), Layout.Registers.size());
  for (unsigned I = 0; I < Call.Args.size(); ++I)
    EXPECT_EQ(Call.Args[I], MedVar::makeConst(41 + I, Layout.SlotBytes));
}

TEST(CallArgumentRecovery, WideIndirectStackValuesSkipOnlyTheirCoveredSlots) {
  for (const Arch A : Architectures) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    auto Image = image(A);
    auto Function = callWithSetup(A, 3, true, false);
    const auto Layout = getTargetRegInfo(A).integerArgumentLayout(Image.Format);
    unsigned Store = 0;
    for (auto &Op : Function.Blocks.front().Ops)
      if (Op.Opcode == NdOp::STORE) {
        if (Store == 0)
          Op.Inputs[1].Size = 2 * Layout.SlotBytes;
        else if (Store == 1) {
          // Leave this half of the wide store without a separate overwrite.
          Op.Opcode = NdOp::COPY;
          Op.Output = Op.Inputs[0];
          Op.NumInputs = 1;
        }
        ++Store;
      }
    recoverCallAbi(Function, A, {}, &Image);
    ASSERT_EQ(Function.CallInfos.size(), 1u);
    const auto &Args = Function.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), registerCount(A) + 2);
    EXPECT_EQ(Args[registerCount(A)].Size, 2 * Layout.SlotBytes);
    EXPECT_EQ(Args.back().ConstVal, 41 + registerCount(A) + 2);
    EXPECT_EQ(Args.back().Size, Layout.SlotBytes);
  }
}

TEST(CallArgumentRecovery, FixedPointerContractsStillRequireUnwrittenInputs) {
  for (const Arch A : Architectures)
    for (bool Tail : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(Tail);
      auto Image = image(A);
      auto Function = callWithSetup(A, 0, true, Tail);
      std::map<va_t, int> Registers{{Callee, registerCount(A)}};
      std::map<va_t, int> Total{{Callee, registerCount(A) + 2}};
      std::map<va_t, bool> Variadic{{Callee, false}};
      const std::map<va_t, PointerVariableCallee> Pointers{
          {Slot, {"", Callee}}};
      recoverCallAbi(Function, A, {}, &Image, &Registers, &Total, nullptr,
                     nullptr, nullptr, nullptr, &Variadic, nullptr, nullptr,
                     nullptr, nullptr, &Pointers);
      ASSERT_EQ(Function.CallInfos.size(), 1u);
      const auto &Call = Function.CallInfos.front();
      ASSERT_EQ(Call.Args.size(), registerCount(A) + 2);
      EXPECT_TRUE(Call.IsIndirect);
      EXPECT_EQ(Call.VarArgFixedCount, -1);
      for (unsigned I = registerCount(A); I < Call.Args.size(); ++I) {
        EXPECT_EQ(Call.Args[I].Kind,
                  Tail ? MedVar::Param : MedVar::Unspecified);
        EXPECT_EQ(
            Call.Args[I].Size,
            getTargetRegInfo(A).integerArgumentLayout(Image.Format).SlotBytes);
      }
    }
}

TEST(CallArgumentRecovery, DarwinVariadicPointersUseTheNamedRegisterPrefix) {
  for (const auto [Tail, Set] : {std::pair{false, -1},
                                 {true, -1},
                                 // Where the caller sets three registers.
                                 {false, 3},
                                 {true, 3}}) {
    SCOPED_TRACE(Tail);
    SCOPED_TRACE(Set);
    auto Image = image(Arch::AArch64);
    Image.Format = BinaryFormat::MachO;
    auto Function = callWithSetup(Arch::AArch64, 2, true, Tail);
    for (auto &Op : Function.Blocks.front().Ops)
      if (Op.Opcode == NdOp::INDIR_CALL)
        Op.CalleeRegisterArgs = Set;
    // Only x0 and x1 are named. The other register writes are scratch values;
    // Darwin passes both unnamed arguments at the start of the stack area.
    std::map<va_t, int> Registers{{Callee, 2}};
    std::map<va_t, int> Total{{Callee, limits::kMaxCallArgs}};
    std::map<va_t, bool> Variadic{{Callee, true}};
    const std::map<va_t, PointerVariableCallee> Pointers{{Slot, {"", Callee}}};
    recoverCallAbi(Function, Arch::AArch64, {}, &Image, &Registers, &Total,
                   nullptr, nullptr, nullptr, nullptr, &Variadic, nullptr,
                   nullptr, nullptr, nullptr, &Pointers);
    ASSERT_EQ(Function.CallInfos.size(), 1u);
    const auto &Call = Function.CallInfos.front();
    EXPECT_TRUE(Call.IsIndirect);
    EXPECT_EQ(Call.VarArgFixedCount, 2);
    ASSERT_EQ(Call.Args.size(), 4u);
    for (unsigned I = 0; I < 4; ++I) {
      ASSERT_TRUE(Call.Args[I].isConst());
      EXPECT_EQ(Call.Args[I].ConstVal, I < 2 ? 41 + I : 47 + I);
    }
    EXPECT_TRUE(Function.Params.empty());
  }
}
TEST(CallArgumentRecovery, ADirectCallMayForwardOneArmOfAnArgumentPhi) {
  enum class Case {
    Join,
    Tail,
    ReplacedAfterCall,
    EarlierCall,
    InBlockCall,
    Write,
    Missing,
    Alias,
    Unknown,
    WrongRegister,
    Short,
    Exception,
    Contract,
    Bounded,
    NoCallee,
    HighHalf,
    ExtraOutput,
    Duplicate,
    SideEntry,
    WrongTag,
    Mixed,
    Incomplete,
    Skipped,
    Narrow,
    Handler,
    Backedge,
    ExtraPath
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Case C :
         {Case::Join,          Case::Tail,        Case::ReplacedAfterCall,
          Case::EarlierCall,   Case::InBlockCall, Case::Write,
          Case::Missing,       Case::Alias,       Case::Unknown,
          Case::WrongRegister, Case::Short,       Case::Exception,
          Case::Contract,      Case::Bounded,     Case::NoCallee,
          Case::HighHalf,      Case::ExtraOutput, Case::Duplicate,
          Case::SideEntry,     Case::WrongTag,    Case::Mixed,
          Case::Incomplete,    Case::Skipped,     Case::Narrow,
          Case::Handler,       Case::Backedge,    Case::ExtraPath}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << " case " << int(C));
      const auto &TRI = getTargetRegInfo(A);
      const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
      auto Image = image(A);
      MedFunc Func;
      Func.Entry = Entry;
      Func.CompleteLiftCoverage = C != Case::Incomplete;
      Func.SkippedSSA = C == Case::Skipped;
      Func.Blocks.resize(3);
      for (unsigned I = 0; I != Func.Blocks.size(); ++I) {
        Func.Blocks[I].Id = I;
        Func.Blocks[I].StartAddr = Entry + I * 16;
        Func.Blocks[I].EndAddr = Entry + (I + 1) * 16;
      }
      auto &First = Func.Blocks[0];
      auto &Other = Func.Blocks[1];
      auto &Join = Func.Blocks[2];
      First.Succs = {1, 2};
      Other.Preds = {0};
      Other.Succs = {2};
      Join.Preds = {0, 1};
      // a2 is not an explicit call-site read before SSA. Only one edge
      // defines it. The other can still supply the incoming third argument.
      const auto A2 = Layout.Registers[2];
      auto In = reg(3, A2, Layout.SlotBytes, A);
      In.SSAVer = -1;
      auto Set = In;
      Set.SSAVer = 0;
      auto Merged = In;
      Merged.SSAVer = 1;
      Other.Ops.push_back(
          operation(NdOp::COPY, Set, {MedVar::makeConst(7, Set.Size)}));
      if (C == Case::Alias)
        In = MedVar::makeUnspecified(In.Size, A);
      if (C == Case::Unknown)
        In.SSAVer = -2;
      if (C == Case::WrongRegister)
        In.RegOff = Layout.Registers[3];
      if (C == Case::Short)
        In.Size /= 2;
      if (C == Case::WrongTag)
        ++In.RenameTag;
      if (C == Case::Mixed) {
        Set.SSAVer = -1;
        Set.Id++;
      }
      Join.Phis.push_back({Merged, {{0, In}, {1, Set}}});
      if (C == Case::HighHalf)
        First.Ops.push_back(operation(NdOp::COPY, reg(4, A2 + 4, 4, A),
                                      {MedVar::makeConst(0, 4)}));
      if (C == Case::ExtraOutput) {
        auto Op = operation(NdOp::COPY, reg(4, Layout.Registers[3], 8, A),
                            {MedVar::makeConst(0, 8)});
        Op.IntrinsicOutputs.push_back(reg(5, A2 + 1, 1, A));
        First.Ops.push_back(Op);
      }
      if (C == Case::Duplicate)
        First.Succs.push_back(2);
      if (C == Case::SideEntry)
        Func.ModuleAnalysisRoots.insert(First.StartAddr + 4);
      if (C == Case::Handler)
        Join.Phis.front().ExceptionalEntry = In;
      if (C == Case::Backedge) {
        Join.Succs = {0};
        First.Preds = {2};
      }
      if (C == Case::ExtraPath)
        Other.Succs.push_back(0);
      if (C == Case::Missing)
        First.Succs.pop_back();
      if (C == Case::Exception)
        First.ExceptionalPreds.push_back(
            {1, Entry, ExceptionalEdgeKind::CxxCleanup});
      if (C == Case::Contract)
        Func.ExactRegisterParameters = true;
      if (C == Case::Bounded)
        Func.MaxRegisterArguments = 2;
      if (C == Case::Write)
        First.Ops.push_back(
            operation(NdOp::COPY, reg(4, A2, 4, A), {MedVar::makeConst(0, 4)}));
      if (C == Case::EarlierCall || C == Case::InBlockCall ||
          C == Case::ReplacedAfterCall) {
        auto Earlier = operation(NdOp::CALL, {}, {MedVar::makeConst(Slot, 8)});
        Earlier.CallSiteId = 1;
        if (C == Case::ReplacedAfterCall)
          Other.Ops.insert(Other.Ops.begin(), Earlier);
        else
          (C == Case::EarlierCall ? First : Join).Ops.push_back(Earlier);
      }
      for (int K = 0; K != 2; ++K)
        Join.Ops.push_back(operation(
            NdOp::COPY, reg(K + 1, Layout.Registers[K], Layout.SlotBytes, A),
            {MedVar::makeConst(K, Layout.SlotBytes)}));
      auto Call = operation(NdOp::CALL, reg(20, TRI.IntReturnReg, 8, A),
                            {MedVar::makeConst(Callee, 8)});
      Call.Addr = Join.StartAddr + 8;
      Call.CallSiteId = 2;
      Call.IsTailCall = C == Case::Tail;
      Join.Ops.push_back(Call);
      const std::map<va_t, std::string> Names{{Callee, "combine"}};
      std::map<va_t, int> Counts;
      if (C != Case::NoCallee)
        Counts[Callee] = C == Case::Narrow ? 2 : 3;
      auto Total = Counts;
      recoverCallAbi(Func, A, Names, &Image, &Counts, &Total);
      const bool Passed =
          C == Case::Join || C == Case::Tail || C == Case::ReplacedAfterCall;
      bool HasThird = false;
      for (const auto &P : Func.Params)
        HasThird |= P.RegOff == A2 && P.Size == TRI.FullRegWidth;
      EXPECT_EQ(HasThird, Passed);
      if (!Passed)
        continue;
      const auto *Info = Func.findCall(Join.Id, Join.Ops.size() - 1);
      ASSERT_TRUE(Info);
      ASSERT_EQ(Info->Args.size(), 3u);
      EXPECT_EQ(Info->Args[2], Merged);
      EXPECT_EQ(Info->Args[2].Kind, MedVar::Reg);
      EXPECT_EQ(Func.Params.size(), 3u);
    }
}

TEST(CallArgumentRecovery, DynamicSetupKeepsUntouchedLeadingInputs) {
  for (Arch A : Architectures) {
    if (A == Arch::X86)
      continue; // i386 forwards values through explicit outgoing stores.
    for (bool Tail : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(Tail);
      auto Image = image(A);
      auto Function = callWithSetup(A, 0, true, Tail);
      auto &Ops = Function.Blocks.front().Ops;
      const auto Layout =
          getTargetRegInfo(A).integerArgumentLayout(Image.Format);
      // Only arg1 is set. Arg0 is forwarded unchanged; later registers have
      // neither a callee declaration nor call setup establishing an input.
      std::erase_if(Ops, [&](const MedOp &Op) {
        return Op.Opcode == NdOp::COPY &&
               Layout.registerIndex(Op.Output.RegOff) != 1;
      });
      recoverCallAbi(Function, A, {}, &Image);
      ASSERT_EQ(Function.CallInfos.size(), 1u);
      ASSERT_EQ(Function.CallInfos.front().Args.size(), 2u);
      EXPECT_EQ(Function.CallInfos.front().Args.front().Kind, MedVar::Param);
      EXPECT_EQ(Function.CallInfos.front().Args.front().RegOff,
                Layout.Registers[0]);
      EXPECT_EQ(Function.CallInfos.front().Args.back().ConstVal, 42u);
      ASSERT_EQ(Function.Params.size(), 1u);
      EXPECT_EQ(Function.Params.front().RegOff, Layout.Registers[0]);
      EXPECT_EQ(Function.Params.front().Size, Layout.SlotBytes);
    }
  }
}

TEST(CallArgumentRecovery, DynamicTargetsAndClobbersCannotInventForwarding) {
  for (Arch A : Architectures) {
    if (A == Arch::X86)
      continue;
    for (bool TargetOnly : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(TargetOnly);
      auto Image = image(A);
      auto Function = callWithSetup(A, 0, true, false);
      const auto Layout =
          getTargetRegInfo(A).integerArgumentLayout(Image.Format);
      auto &Ops = Function.Blocks.front().Ops;
      std::erase_if(Ops, [&](const MedOp &Op) {
        return Op.Opcode == NdOp::COPY &&
               Layout.registerIndex(Op.Output.RegOff) != 1;
      });
      if (TargetOnly) {
        Ops.back().Inputs[0] = Ops.front().Output;
      } else {
        Ops.insert(Ops.begin(),
                   operation(NdOp::CALL, {},
                             {MedVar::makeConst(
                                 Callee, getTargetRegInfo(A).PointerSize)}));
      }
      recoverCallAbi(Function, A, {}, &Image);
      ASSERT_FALSE(Function.CallInfos.empty());
      if (TargetOnly)
        EXPECT_TRUE(Function.CallInfos.back().Args.empty());
      for (const auto &Argument : Function.CallInfos.back().Args)
        EXPECT_NE(Argument.Kind, MedVar::Param);
      EXPECT_TRUE(Function.Params.empty());
    }
  }
}

} // namespace
