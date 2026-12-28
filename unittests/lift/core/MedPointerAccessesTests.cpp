//===- MedPointerAccessesTests.cpp - What code does through a pointer -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/ir/med/MedPointerAccesses.h"

#include <initializer_list>

namespace {

using namespace neverd;
using Use = MedPointerAccess::Use;

enum : int { kRCX = 3, kRDX = 4, kR10 = 5, kR8 = 6 };
/// Their offsets in x86-64's register space.
constexpr uint64_t RCX = 8, RDX = 16, R8 = 64, R10 = 80;

MedVar reg(int Id, uint64_t RegOff, int Version, uint16_t Size = 8) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.TheArch = Arch::X64;
  V.Id = Id;
  V.SSAVer = Version;
  V.Size = Size;
  V.RegOff = RegOff;
  return V;
}
MedVar rcx(int Version) { return reg(kRCX, RCX, Version); }
MedVar rdx(int Version) { return reg(kRDX, RDX, Version); }
MedVar r10(int Version) { return reg(kR10, R10, Version); }
MedVar r8b(int Version) { return reg(kR8, R8, Version, 1); }

MedVar temp(int Id, int Version, uint16_t Size = 8) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.TheArch = Arch::X64;
  V.Id = Id;
  V.SSAVer = Version;
  V.Size = Size;
  return V;
}

MedVar none() {
  MedVar V;
  V.Id = -1;
  return V;
}

MedVar constant(uint64_t Value, uint16_t Size) {
  return MedVar::makeConst(Value, Size);
}

MedOp op(va_t Addr, NdOp Opcode, MedVar Output,
         std::initializer_list<MedVar> Inputs) {
  MedOp Result;
  Result.Addr = Addr;
  Result.Opcode = Opcode;
  Result.Output = Output;
  for (const MedVar &Input : Inputs)
    Result.addInput(Input);
  return Result;
}

/// KeInitializeApc's stores through its first argument in MedIR, a read
/// through its second, a list entry's address passed on, and a load from a
/// constant address.
MedFunc initializeApc() {
  MedFunc Func;
  Func.Entry = 0x1000;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.Ops = {
      op(0x1000, NdOp::COPY, rcx(0), {rcx(0)}),
      op(0x1003, NdOp::STORE, none(), {rcx(0), constant(0x12, 1)}),
      op(0x1006, NdOp::INT_ADD, temp(5, 2), {rcx(0), constant(2, 8)}),
      op(0x1006, NdOp::STORE, none(), {temp(5, 2), constant(0x58, 1)}),
      op(0x100a, NdOp::COPY, r10(1), {rcx(0)}),
      op(0x100d, NdOp::INT_ADD, temp(5, 9), {r10(1), constant(0x28, 8)}),
      op(0x100d, NdOp::STORE, none(), {temp(5, 9), rdx(0)}),
      op(0x1011, NdOp::INT_ADD, temp(5, 7), {rcx(0), constant(0x50, 8)}),
      op(0x1011, NdOp::STORE, none(), {temp(5, 7), r8b(0)}),
      op(0x1015, NdOp::INT_ADD, temp(5, 34), {rdx(0), constant(0x24A, 8)}),
      op(0x1015, NdOp::LOAD, temp(12, 6, 1), {temp(5, 34)}),
      // lea rdx, [rcx+10h]; call InitializeListHead
      op(0x1019, NdOp::INT_ADD, temp(20, 1), {rcx(0), constant(0x10, 8)}),
      op(0x101d, NdOp::CALL, none(), {constant(0x2000, 8), temp(20, 1)}),
      // A pointer before the record: CONTAINING_RECORD's subtraction.
      op(0x1022, NdOp::INT_SUB, temp(21, 1), {rcx(0), constant(0x10, 8)}),
      op(0x1022, NdOp::LOAD, temp(22, 1, 1), {temp(21, 1)}),
      op(0x1026, NdOp::LOAD, temp(23, 1), {constant(0x3000, 8)}),
  };
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

} // namespace

TEST(MedPointerAccesses, GathersTheAccessesThroughAPointer) {
  const MedFunc Func = initializeApc();
  const MedPointerAccesses Accesses(Func);
  const std::vector<MedPointerAccess> Through = Accesses.through(rcx(0));
  // A copy of the pointer is the pointer.
  const std::vector<MedPointerAccess> Expected = {
      {0x1003, 0x00, 1, Use::Write},   {0x1006, 0x02, 1, Use::Write},
      {0x100d, 0x28, 8, Use::Write},   {0x1011, 0x50, 1, Use::Write},
      {0x1019, 0x10, 0, Use::Address}, {0x1022, -0x10, 1, Use::Read}};
  EXPECT_EQ(Through, Expected);
  EXPECT_EQ(Accesses.through(rdx(0)),
            (std::vector<MedPointerAccess>{{0x1015, 0x24A, 1, Use::Read}}));
}

TEST(MedPointerAccesses, SelectAgreesOnTheWholeAddressOrKeepsItsOwnBase) {
  MedFunc Func;
  auto &Ops = Func.Blocks.emplace_back().Ops;
  const auto Choice = temp(3, 1);
  Ops = {op(0x10, NdOp::INT_ADD, temp(1, 1), {rcx(0), constant(16, 8)}),
         op(0x20, NdOp::INT_ADD, temp(2, 1), {constant(16, 8), rcx(0)}),
         op(0x30, NdOp::SELECT, Choice, {r8b(0), temp(1, 1), temp(2, 1)}),
         op(0x40, NdOp::INT_SUB, temp(4, 1), {Choice, constant(4, 8)}),
         op(0x50, NdOp::LOAD, temp(5, 1, 4), {temp(4, 1)})};
  auto Check = [&](bool Match) {
    const MedPointerAccesses Uses(Func);
    const auto At = Uses.at(0x50);
    ASSERT_TRUE(At);
    EXPECT_EQ(At->first, Match ? rcx(0) : Choice);
    EXPECT_EQ(At->second,
              (MedPointerAccess{0x50, Match ? 12 : -4, 4, Use::Read}));
    const auto Through = Uses.through(At->first);
    ASSERT_FALSE(Through.empty());
    EXPECT_EQ(Through.back(), At->second);
  };
  Check(true);
  Ops[1].Inputs[1] = rcx(1);
  Check(false);
  Ops[1].Inputs[1] = rdx(0);
  Check(false);
  Ops[1].Inputs[1] = rcx(0);
  Ops[1].Inputs[0] = constant(17, 8);
  Check(false);
  Ops[1].Inputs[0] = constant(16, 8);
  Ops[2].Inputs[2] = temp(2, 1, 4);
  Check(false);
  Ops[2].Inputs[2] = constant(0, 8);
  Check(false);
}

TEST(MedPointerAccesses, PhiNeedsAllOrdinaryIncomingAddresses) {
  MedFunc Func;
  Func.Blocks.resize(3);
  for (int I = 0; I < 2; ++I) {
    auto &Block = Func.Blocks[I];
    Block.Id = I;
    Block.Succs = {2};
    Block.Ops = {
        op(0x100 + I, NdOp::INT_ADD, temp(I, 1), {rcx(0), constant(24, 8)})};
  }
  auto &Join = Func.Blocks[2];
  Join.Id = 2;
  Join.StartAddr = 0x200;
  Join.Preds = {0, 1};
  auto &Phi = Join.Phis.emplace_back();
  Phi.Output = temp(2, 1);
  Phi.Args = {{1, temp(1, 1)}, {0, temp(0, 1)}};
  Join.Ops = {op(0x200, NdOp::STORE, none(), {Phi.Output, constant(42, 4)})};
  auto Check = [&](bool Match) {
    const MedPointerAccesses Uses(Func);
    const auto At = Uses.at(0x200);
    ASSERT_TRUE(At);
    EXPECT_EQ(At->first, Match ? rcx(0) : Phi.Output);
    EXPECT_EQ(At->second,
              (MedPointerAccess{0x200, Match ? 24 : 0, 4, Use::Write}));
  };
  Check(true);
  Phi.ExceptionalEntry = rdx(0);
  Check(false);
  Phi.ExceptionalEntry.reset();
  Join.ExceptionalPreds.emplace_back();
  Check(false);
  Join.ExceptionalPreds.clear();
  Func.ModuleAnalysisRoots.insert(Join.StartAddr);
  Check(false);
  Func.ModuleAnalysisRoots.clear();
  Phi.Args[0].second = Phi.Output;
  Check(false);
  Phi.Args[0] = {0, temp(1, 1)};
  Check(false);
  Phi.Args.pop_back();
  Check(false);
}

TEST(MedPointerAccesses, NarrowOrOverflowingPathsCannotProveAJoin) {
  MedFunc Func;
  auto &Ops = Func.Blocks.emplace_back().Ops;
  const auto Pointer = temp(1, 1, 4);
  const auto Inner = temp(2, 1, 4);
  const auto Choice = temp(3, 1, 4);
  const auto End = temp(4, 1, 4);
  Ops = {op(0x10, NdOp::INT_ADD, Inner, {Pointer, constant(8, 4)}),
         op(0x20, NdOp::SELECT, Choice, {r8b(0), Inner, Inner}),
         op(0x30, NdOp::INT_ADD, End, {Choice, constant(8, 4)})};
  auto Check = [&](MedVar Expected, int64_t Offset) {
    const auto Base = MedPointerAccesses(Func).baseOf(Ops.back().Output);
    ASSERT_TRUE(Base);
    EXPECT_EQ(Base->first, Expected);
    EXPECT_EQ(Base->second, Offset);
  };
  Check(Pointer, 16);
  Ops.back().Inputs[1] = constant(INT32_MAX, 4);
  Check(Choice, INT32_MAX);
  Ops.back().Inputs[1] = constant(8, 4);
  Ops.back().Output.Size = 2;
  Check(Choice, 8);
  Ops.back().Output = End;
  Ops.front().Inputs[1] = constant(0xff, 1);
  Check(Choice, 8);
  Ops.front().Inputs[1] = constant(8, 4);
  Ops.front().Inputs[0] = MedVar::makeUnspecified(4, Arch::X86);
  Check(Choice, 8);
  // A cycle through a copy cannot turn into evidence by spending more work.
  Ops.front() = op(0x10, NdOp::COPY, Inner, {Choice});
  Check(Choice, 8);
}

TEST(MedPointerAccesses, FindsThePointerOfAnInstruction) {
  const MedFunc Func = initializeApc();
  const MedPointerAccesses Accesses(Func);
  const auto Store = Accesses.at(0x100d);
  ASSERT_TRUE(Store);
  EXPECT_EQ(Store->first, rcx(0));
  EXPECT_EQ(Store->second, (MedPointerAccess{0x100d, 0x28, 8, Use::Write}));
  const auto Lea = Accesses.at(0x1019);
  ASSERT_TRUE(Lea);
  EXPECT_EQ(Lea->second.Kind, Use::Address);
  EXPECT_EQ(Lea->second.Offset, 0x10);
  // A constant address is no pointer's, and a call reaches no memory.
  EXPECT_FALSE(Accesses.at(0x1026));
  EXPECT_FALSE(Accesses.at(0x101d));
  const auto Base = Accesses.baseOf(temp(5, 9));
  ASSERT_TRUE(Base);
  EXPECT_EQ(Base->first, rcx(0));
  EXPECT_EQ(Base->second, 0x28);
}
