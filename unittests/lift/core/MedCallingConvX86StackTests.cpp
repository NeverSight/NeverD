//===- MedCallingConvX86StackTests.cpp - i386 stack parameter recovery
//-------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Stack-address forwarding and independent cyclic offset queries.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedIR.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace {

using namespace neverd;
using med_calling_conv_detail::detectCdeclStackParams;

MedVar temp(int Id, int SSAVer, uint16_t Size, Arch TheArch) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.SSAVer = SSAVer;
  V.Size = Size;
  V.TheArch = TheArch;
  return V;
}

MedVar reg(int Id, int SSAVer, uint16_t Size, uint64_t RegOff, Arch TheArch) {
  auto V = temp(Id, SSAVer, Size, TheArch);
  V.Kind = MedVar::Reg;
  V.RegOff = RegOff;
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
  auto Op = unary(Opcode, Output, Left);
  Op.addInput(Right);
  return Op;
}

TEST(MedCallingConvX86Stack, ACallbackStackIsNotTheCallersArgumentList) {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  using Root = MedOp::RegistrationRootKind;
  const auto Count = [&](Root Kind, BinaryFormat Format, bool AnalysisOnly,
                         bool Renamed = false) {
    MedFunc F;
    F.Entry = 0x1000;
    F.AnalysisOnly = AnalysisOnly;
    auto &Entry = F.Blocks.emplace_back();
    Entry.StartAddr = F.Entry;
    Entry.Id = 0;
    const auto SP = reg(1, 0, 4, TRI.StackPointer, Arch::X86);
    Entry.Ops.push_back(unary(NdOp::COPY, SP, SP));
    auto &Runtime = F.Blocks.emplace_back();
    Runtime.StartAddr = 0x1100;
    Runtime.Id = 1;
    auto Base = reg(1, 1, 4, TRI.StackPointer, Arch::X86);
    auto Restore = unary(NdOp::COPY, Base, SP);
    Restore.RegistrationRoot = Kind;
    const bool Resumed = Kind == Root::RestoredStackPointer;
    if (Resumed)
      Restore.RegistrationStackOffset = -28;
    Runtime.Ops.push_back(Restore);
    if (Renamed)
      ++Base.RenameTag;
    const auto Addr = temp(2, 0, 4, Arch::X86);
    Runtime.Ops.push_back(
        binary(NdOp::INT_ADD, Addr, Base, MedVar::makeConst(36, 4)));
    Runtime.Ops.push_back(unary(NdOp::LOAD, temp(3, 0, 4, Arch::X86), Addr));
    detectCdeclStackParams(F, Arch::X86, Format);
    return F.Params.size();
  };
  for (bool AnalysisOnly : {false, true}) {
    EXPECT_EQ(
        Count(Root::CallbackStackPointer, BinaryFormat::COFF, AnalysisOnly),
        0u);
    EXPECT_EQ(
        Count(Root::RestoredStackPointer, BinaryFormat::COFF, AnalysisOnly),
        AnalysisOnly ? 1u : 0u);
    EXPECT_EQ(
        Count(Root::RestoredStackPointer, BinaryFormat::ELF, AnalysisOnly), 0u);
    EXPECT_EQ(Count(Root::RestoredStackPointer, BinaryFormat::COFF,
                    AnalysisOnly,
                    /*Renamed=*/true),
              0u);
  }
}

TEST(MedCallingConvX86Stack, ForwardedAddressesRequireAProvenOutput) {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  for (auto Opcode : {NdOp::COPY, NdOp::INT_ADD, NdOp::INT_SUB, NdOp::SUBBYTES,
                      NdOp::INT_ZEXT, NdOp::INT_SEXT, NdOp::INT_XOR})
    for (bool RegisterOutput : {false, true})
      for (bool EarlierOpaqueDefinition : {false, true}) {
        SCOPED_TRACE(testing::Message() << int(Opcode) << ':' << RegisterOutput
                                        << ':' << EarlierOpaqueDefinition);
        MedFunc F;
        F.Blocks.resize(1);
        auto &B = F.Blocks[0];
        const auto SP = reg(1, 0, 4, TRI.StackPointer, Arch::X86);
        B.Ops.push_back(unary(NdOp::COPY, SP, SP));
        const auto Address = temp(2, 0, 4, Arch::X86);
        B.Ops.push_back(
            binary(NdOp::INT_ADD, Address, SP, MedVar::makeConst(4, 4)));
        B.Ops.push_back(unary(NdOp::LOAD, temp(3, 0, 4, Arch::X86), Address));
        const unsigned Bytes =
            Opcode == NdOp::INT_ZEXT || Opcode == NdOp::INT_SEXT ? 8 : 4;
        const auto Output = RegisterOutput
                                ? reg(4, 0, Bytes, TRI.IntReturnReg, Arch::X86)
                                : temp(4, 0, Bytes, Arch::X86);
        if (EarlierOpaqueDefinition)
          B.Ops.push_back(
              unary(NdOp::COPY, Output, MedVar::makeConst(0, Bytes)));
        auto Forward = unary(Opcode, Output, Address);
        if (Opcode == NdOp::INT_ADD || Opcode == NdOp::INT_SUB ||
            Opcode == NdOp::SUBBYTES || Opcode == NdOp::INT_XOR)
          Forward.addInput(MedVar::makeConst(0, 4));
        B.Ops.push_back(Forward);

        detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

        ASSERT_EQ(F.Params.size(), 1u);
        const bool Escapes = RegisterOutput || EarlierOpaqueDefinition ||
                             Opcode == NdOp::INT_XOR;
        if (Escapes) {
          EXPECT_EQ(F.MutableStackParamHomes,
                    (std::vector<std::pair<int, int64_t>>{{0, 4}}));
          EXPECT_EQ(B.Ops[2].Opcode, NdOp::LOAD);
        } else {
          EXPECT_TRUE(F.MutableStackParamHomes.empty());
          EXPECT_EQ(B.Ops[2].Opcode, NdOp::COPY);
          EXPECT_EQ(B.Ops[2].Inputs[0].Kind, MedVar::Param);
          EXPECT_EQ(B.Ops[2].Inputs[0].Id, 0);
        }
      }
}

MedFunc alternatingArgumentAddresses() {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  MedFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(2);
  auto &Entry = F.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  Entry.EndAddr = 0x1010;
  Entry.Succs = {1};
  const auto SP = reg(1, 0, 4, TRI.StackPointer, Arch::X86);
  Entry.Ops.push_back(unary(NdOp::COPY, SP, SP));
  const auto First = temp(4, 0, 4, Arch::X86);
  const auto Second = temp(5, 0, 4, Arch::X86);
  Entry.Ops.push_back(
      binary(NdOp::INT_ADD, First, SP, MedVar::makeConst(4, 4)));
  Entry.Ops.push_back(
      binary(NdOp::INT_ADD, Second, SP, MedVar::makeConst(8, 4)));
  auto &Body = F.Blocks[1];
  Body.Id = 1;
  Body.StartAddr = Entry.EndAddr;
  Body.EndAddr = 0x1020;
  Body.Preds = {0, 1};
  Body.Succs = {1};
  const auto A = temp(2, 0, 4, Arch::X86);
  const auto B = temp(2, 1, 4, Arch::X86);
  PhiNode PhiA;
  PhiA.Output = A;
  PhiA.Args = {{1, B}, {0, First}};
  PhiNode PhiB;
  PhiB.Output = B;
  PhiB.Args = {{1, A}, {0, Second}};
  Body.Phis = {PhiA, PhiB};
  Body.Ops.push_back(unary(NdOp::LOAD, temp(6, 0, 4, Arch::X86), A));
  Body.Ops.push_back(unary(NdOp::LOAD, temp(7, 0, 4, Arch::X86), B));
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(0x2000, 4));
  Call.addInput(A);
  Call.addInput(B);
  Body.Ops.push_back(Call);
  return F;
}

TEST(MedCallingConvX86Stack, PhiCycleOffsetsRemainSpecificToEachQueryRoot) {
  for (bool ReverseBlocks : {false, true}) {
    SCOPED_TRACE(ReverseBlocks);
    MedFunc F = alternatingArgumentAddresses();
    if (ReverseBlocks)
      std::reverse(F.Blocks.begin(), F.Blocks.end());

    detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

    ASSERT_EQ(F.Params.size(), 2u);
    EXPECT_FALSE(F.IsVariadic);
    // The pointers swap on each iteration. Both incoming homes must be
    // initialized, and neither read can be replaced by one fixed parameter.
    EXPECT_EQ(F.MutableStackParamHomes,
              (std::vector<std::pair<int, int64_t>>{{0, 4}, {1, 8}}));
    const auto &Result = F.Blocks[ReverseBlocks ? 0 : 1];
    EXPECT_EQ(Result.Ops[0].Opcode, NdOp::LOAD);
    EXPECT_EQ(Result.Ops[1].Opcode, NdOp::LOAD);
  }
}

TEST(MedCallingConvX86Stack, WideReadCoversEveryWordOfEachChoice) {
  MedFunc F = alternatingArgumentAddresses();
  auto &Ops = F.Blocks[1].Ops;
  Ops.resize(1);
  Ops.front().Output.Size = 8;

  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

  ASSERT_EQ(F.Params.size(), 3u);
  EXPECT_FALSE(F.IsVariadic);
  EXPECT_EQ(F.MutableStackParamHomes,
            (std::vector<std::pair<int, int64_t>>{{0, 4}, {1, 8}, {2, 12}}));
  EXPECT_EQ(F.Blocks[1].Ops.front().Opcode, NdOp::LOAD);
}

TEST(MedCallingConvX86Stack, AmbiguousEntryCannotSeedAlternatingAddresses) {
  MedFunc F = alternatingArgumentAddresses();
  F.Blocks[1].StartAddr = F.Entry;
  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);
  EXPECT_TRUE(F.Params.empty());
  EXPECT_TRUE(F.MutableStackParamHomes.empty());
  EXPECT_EQ(F.Blocks[1].Ops.front().Opcode, NdOp::LOAD);
}

TEST(MedCallingConvX86Stack, IncompleteChoicesDoNotEstablishFixedArguments) {
  for (bool MissingSource : {false, true}) {
    SCOPED_TRACE(MissingSource);
    MedFunc F = alternatingArgumentAddresses();
    auto &Second = F.Blocks[1].Phis[1];
    if (MissingSource)
      Second.Args[1].second = temp(9, 0, 4, Arch::X86);
    else
      Second.Args[0].first =
          0; // Duplicate the entry edge and omit the backedge.
    detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);
    EXPECT_LT(F.Params.size(), 2u);
    EXPECT_EQ(F.Blocks[1].Ops[0].Opcode, NdOp::LOAD);
    EXPECT_EQ(F.Blocks[1].Ops[1].Opcode, NdOp::LOAD);
  }
}

TEST(MedCallingConvX86Stack, FixedReadAndDynamicWalkKeepBothKindsOfEvidence) {
  MedFunc F = alternatingArgumentAddresses();
  auto &Body = F.Blocks[1];
  Body.Ops.resize(1);
  const auto Index = temp(9, 0, 4, Arch::X86);
  const auto Address = temp(10, 0, 4, Arch::X86);
  Body.Ops.push_back(
      binary(NdOp::INT_ADD, Address, Body.Phis[0].Output, Index));
  Body.Ops.push_back(unary(NdOp::LOAD, temp(11, 0, 4, Arch::X86), Address));

  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

  ASSERT_EQ(F.Params.size(), 2u);
  EXPECT_TRUE(F.IsVariadic);
  EXPECT_EQ(F.VariadicOverflowBase, 12);
  EXPECT_EQ(F.Blocks[1].Ops[0].Opcode, NdOp::LOAD);
  EXPECT_EQ(F.Blocks[1].Ops[2].Opcode, NdOp::LOAD);
}

TEST(MedCallingConvX86Stack, PointerStoreDoesNotProveAnIncomingRead) {
  MedFunc F = alternatingArgumentAddresses();
  auto &Body = F.Blocks[1];
  MedOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(Body.Phis[0].Output);
  Store.addInput(MedVar::makeConst(1, 4));
  Body.Ops = {Store};
  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);
  EXPECT_LT(F.Params.size(), 2u);
  EXPECT_EQ(F.Blocks[1].Ops.front().Opcode, NdOp::STORE);
}

TEST(MedCallingConvX86Stack,
     OnlySelectedWordsNeedHomesUnlessTheAddressEscapes) {
  for (bool Escapes : {false, true}) {
    SCOPED_TRACE(Escapes);
    MedFunc F = alternatingArgumentAddresses();
    F.Blocks[0].Ops.back().Inputs[1] = MedVar::makeConst(16, 4);
    if (!Escapes)
      F.Blocks[1].Ops.resize(2);

    detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

    ASSERT_EQ(F.Params.size(), 4u);
    EXPECT_FALSE(F.IsVariadic);
    if (Escapes)
      EXPECT_EQ(F.MutableStackParamHomes,
                (std::vector<std::pair<int, int64_t>>{
                    {0, 4}, {1, 8}, {2, 12}, {3, 16}}));
    else
      EXPECT_EQ(F.MutableStackParamHomes,
                (std::vector<std::pair<int, int64_t>>{{0, 4}, {3, 16}}));
  }
}

TEST(MedCallingConvX86Stack,
     WideWriteProtectsAdjacentReadWithoutAddingParameters) {
  MedFunc F = alternatingArgumentAddresses();
  auto &Entry = F.Blocks[0];
  Entry.Ops.back().Inputs[1] = MedVar::makeConst(16, 4);
  const auto Adjacent = temp(12, 0, 4, Arch::X86);
  Entry.Ops.push_back(binary(NdOp::INT_ADD, Adjacent, Entry.Ops.front().Output,
                             MedVar::makeConst(8, 4)));
  auto &Body = F.Blocks[1];
  Body.Ops.resize(1);
  MedOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(Body.Phis[1].Output);
  Store.addInput(MedVar::makeConst(0, 8));
  Body.Ops.push_back(Store);
  Body.Ops.push_back(unary(NdOp::LOAD, temp(13, 0, 4, Arch::X86), Adjacent));

  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

  ASSERT_EQ(F.Params.size(), 4u);
  EXPECT_FALSE(F.IsVariadic);
  EXPECT_EQ(F.MutableStackParamHomes,
            (std::vector<std::pair<int, int64_t>>{{0, 4}, {1, 8}, {3, 16}}));
  EXPECT_EQ(F.Blocks[1].Ops[2].Opcode, NdOp::LOAD);
}

} // namespace
