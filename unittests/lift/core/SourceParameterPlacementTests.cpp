//===- SourceParameterPlacementTests.cpp - Source parameter placement ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where each convention passes the parameters of a source signature.  The
/// decompiler matches a recovered parameter to the source parameter by these
/// locations, never by position: System V passes `f(double x, int n)` with n
/// in the first integer register, and a 16-byte record in two registers.
/// Placement stops at a parameter whose place the rules cannot be sure of.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/lift/X86/X86Regs.h"

#include <iterator>
#include <vector>

using namespace neverd;

namespace {

#define SOURCE_PARAMETER_VALUE(Type, Name, Value) constexpr Type Name = Value;
#include "SourceParameterPlacementFixtures.def"

TypeRef intType(uint16_t Size) { return NdType::makeInt(Size, true); }
TypeRef floatType(uint16_t Size) { return NdType::makeFloat(Size); }

/// A record of \p Size bytes laid out as \p Leaves.
TypeRef record(uint16_t Size, NdRecordPassing Passing,
               std::vector<NdScalarLeaf> Leaves, uint16_t Align) {
  auto T = std::make_shared<NdType>();
  T->Kind = NdTypeKind::Struct;
  T->Size = Size;
  T->Passing = Passing;
  T->ScalarLeaves = std::move(Leaves);
  T->Alignment = Align;
  return T;
}

/// struct { long a, b; } as C passes it.
TypeRef pairOfLongs(NdRecordPassing Passing = NdRecordPassing::ByValue) {
  return record(16, Passing, {{0, 8, false}, {8, 8, false}}, 8);
}

SourceParameterPlacement place(Arch A, BinaryFormat F, TypeRef Return,
                               std::vector<TypeRef> Params) {
  auto Placement = placeSourceParameters(A, F, Return, Params);
  EXPECT_TRUE(Placement.has_value());
  return Placement.value_or(SourceParameterPlacement());
}

uint64_t integerRegister(Arch A, BinaryFormat F, size_t Index) {
  return getTargetRegInfo(A).integerArgumentLayout(F).Registers[Index];
}

uint64_t floatingRegister(Arch A, size_t Index) {
  return getTargetRegInfo(A).FPParamRegs[Index];
}

int64_t stackBase(Arch A, BinaryFormat F) {
  return getTargetRegInfo(A).integerArgumentLayout(F).EntryStackBase;
}

void expectRegister(const SourceParameterPiece &Piece,
                    SourceABICarrierKind Kind, uint64_t Register,
                    uint16_t Offset, uint16_t Bytes, bool Indirect = false) {
  EXPECT_EQ(Piece.Location.Kind, Kind);
  EXPECT_EQ(Piece.Location.RegisterOffset, Register);
  EXPECT_EQ(Piece.Offset, Offset);
  EXPECT_EQ(Piece.Location.ValueBytes, Bytes);
  EXPECT_EQ(Piece.Indirect, Indirect);
}

void expectStack(const SourceParameterPiece &Piece, int64_t EntryOffset,
                 uint16_t Bytes, bool Indirect = false) {
  EXPECT_EQ(Piece.Location.Kind, SourceABICarrierKind::Stack);
  EXPECT_EQ(Piece.Location.EntryStackOffset, EntryOffset);
  EXPECT_EQ(Piece.Location.ValueBytes, Bytes);
  EXPECT_EQ(Piece.Indirect, Indirect);
}

constexpr auto IntegerReg = SourceABICarrierKind::IntegerRegister;
constexpr auto FloatingReg = SourceABICarrierKind::FloatingRegister;
constexpr Arch X64 = Arch::X64;
constexpr BinaryFormat ELF = BinaryFormat::ELF;

constexpr Arch ARM32 = Arch::ARM;
constexpr BinaryFormat COFF = BinaryFormat::COFF;

TEST(SourceParameterPlacement, M68KUsesTheLowBytesOfEachStackWord) {
  auto Pointer = NdType::makePtr();
  Pointer->Size = 4;
  auto Placement = placeSourceParameters(
      Arch::M68K, ELF, intType(4),
      {intType(1), intType(2), intType(4), intType(8), Pointer});
  ASSERT_TRUE(Placement);
  ASSERT_EQ(Placement->Parameters.size(), 5u);
  for (const auto &Pieces : Placement->Parameters)
    ASSERT_EQ(Pieces.size(), 1u);
  // Both m68k-linux-gnu-gcc -m68000 and clang --target=m68k-linux-gnu
  // load these first three scalars from 7(SP), 10(SP) and 12(SP).
  expectStack(Placement->Parameters[0][0], 7, 1);
  expectStack(Placement->Parameters[1][0], 10, 2);
  expectStack(Placement->Parameters[2][0], 12, 4);
  expectStack(Placement->Parameters[3][0], 16, 8);
  expectStack(Placement->Parameters[4][0], 24, 4);
  EXPECT_FALSE(placeSourceParameters(Arch::M68K, COFF, intType(4), {Pointer}));
  EXPECT_FALSE(placeSourceParameters(Arch::M68K, ELF, floatType(4), {Pointer}));
  EXPECT_FALSE(
      placeSourceParameters(Arch::M68K, ELF, intType(4), {Pointer}, true));
  Pointer->Size = 8;
  EXPECT_FALSE(placeSourceParameters(Arch::M68K, ELF, Pointer, {}));
}

TEST(SourceParameterPlacement, AAPCSPairsADoublewordAtAnEvenRegister) {
  // f(int a, long long b, int c): b skips r1 for r2:r3, its low word first
  // (C.3, C.4), and c, with no core register left, takes the first stack
  // slot.
  const auto P =
      place(ARM32, ELF, intType(4), {intType(4), intType(8), intType(4)});
  ASSERT_EQ(P.Parameters.size(), 3u);
  ASSERT_EQ(P.Parameters[0].size(), 1u);
  expectRegister(P.Parameters[0][0], IntegerReg, integerRegister(ARM32, ELF, 0),
                 0, 4);
  ASSERT_EQ(P.Parameters[1].size(), 2u);
  expectRegister(P.Parameters[1][0], IntegerReg, integerRegister(ARM32, ELF, 2),
                 0, 4);
  expectRegister(P.Parameters[1][1], IntegerReg, integerRegister(ARM32, ELF, 3),
                 4, 4);
  ASSERT_EQ(P.Parameters[2].size(), 1u);
  expectStack(P.Parameters[2][0], stackBase(ARM32, ELF), 4);
}

TEST(SourceParameterPlacement, AAPCSNeverSplitsADoublewordNorBackFillsACore) {
  // f(int, int, int, long long d, int e): d does not fit r3 and goes on the
  // stack whole; e follows it there, although r3 is free (C.6-C.8).
  const auto P =
      place(ARM32, ELF, intType(4),
            {intType(4), intType(4), intType(4), intType(8), intType(4)});
  ASSERT_EQ(P.Parameters.size(), 5u);
  expectRegister(P.Parameters[2][0], IntegerReg, integerRegister(ARM32, ELF, 2),
                 0, 4);
  ASSERT_EQ(P.Parameters[3].size(), 1u);
  expectStack(P.Parameters[3][0], stackBase(ARM32, ELF), 8);
  ASSERT_EQ(P.Parameters[4].size(), 1u);
  expectStack(P.Parameters[4][0], stackBase(ARM32, ELF) + 8, 4);
  // A doubleword after one stack word starts at the next 8-byte slot.
  const auto Q = place(
      ARM32, ELF, NdType::makeVoid(),
      {intType(4), intType(4), intType(4), intType(4), intType(4), intType(8)});
  ASSERT_EQ(Q.Parameters.size(), 6u);
  expectStack(Q.Parameters[4][0], stackBase(ARM32, ELF), 4);
  expectStack(Q.Parameters[5][0], stackBase(ARM32, ELF) + 8, 8);
}

TEST(SourceParameterPlacement, AAPCSVFPBackFillsASingleADoubleSkipped) {
  // Windows on ARM passes f(float a, double b, float c, int n) with a in
  // s0, b in d1, c back in s1 and n in r0 (C.1).
  const auto P = place(ARM32, COFF, intType(4),
                       {floatType(4), floatType(8), floatType(4), intType(4)});
  ASSERT_EQ(P.Parameters.size(), 4u);
  expectRegister(P.Parameters[0][0], FloatingReg, armreg::D(0), 0, 4);
  expectRegister(P.Parameters[1][0], FloatingReg, armreg::D(1), 0, 8);
  expectRegister(P.Parameters[2][0], FloatingReg, armreg::D(0) + 4, 0, 4);
  expectRegister(P.Parameters[3][0], IntegerReg,
                 integerRegister(ARM32, COFF, 0), 0, 4);
}

TEST(SourceParameterPlacement, AAPCSPlacesNoFloatWhereTheVariantIsUnknown) {
  // An ELF image's header says which variant it calls with, which these
  // rules do not read: placement stops at the double.
  const auto P = place(ARM32, ELF, intType(4), {intType(4), floatType(8)});
  EXPECT_EQ(P.Parameters.size(), 1u);
}

/// A record of \p Fields at their natural offsets, as Go's debug information
/// lays it out: the convention that passes it is Go's, not C's.
TypeRef goRecord(std::vector<TypeRef> Fields) {
  auto T = NdType::makeStruct(std::move(Fields), 8);
  T->Passing = NdRecordPassing::Unknown;
  return T;
}
TypeRef goString() {
  return goRecord({NdType::makePtr(NdType::makeInt(1, false)), intType(8)});
}
TypeRef goSlice() {
  return goRecord({NdType::makePtr(intType(8)), intType(8), intType(8)});
}
TypeRef goInterface() {
  return goRecord({NdType::makePtr(NdType::makeVoid()),
                   NdType::makePtr(NdType::makeVoid())});
}
/// struct{}, which Go's debug information gives no members and no bytes.
TypeRef goEmpty() {
  auto T = std::make_shared<NdType>();
  T->Kind = NdTypeKind::Struct;
  return T;
}
TypeRef goArray(TypeRef Element, uint32_t Count) {
  const uint16_t Size = static_cast<uint16_t>(Element->Size * Count);
  return NdType::makeArray(std::move(Element), Count, Size);
}

/// Go's integer argument registers on x86-64, in order.
const uint64_t GoAMD64[] = {x86reg::RAX, x86reg::RBX, x86reg::RCX,
                            x86reg::RDI, x86reg::RSI, x86reg::R8,
                            x86reg::R9,  x86reg::R10, x86reg::R11};

TEST(SourceParameterPlacement, GoPassesEachWordOfAStringASliceAndAnInterface) {
  // func(a string, xs []int, s Shape, f float64): a in RAX and RBX, xs in
  // RCX, RDI and RSI, s in R8 and R9, f in X0.
  const auto P = placeGoParameters(
      X64, {goString(), goSlice(), goInterface(), floatType(8)});
  ASSERT_TRUE(P);
  ASSERT_EQ(P->Parameters.size(), 4u);
  ASSERT_EQ(P->Parameters[0].size(), 2u);
  expectRegister(P->Parameters[0][0], IntegerReg, GoAMD64[0], 0, 8);
  expectRegister(P->Parameters[0][1], IntegerReg, GoAMD64[1], 8, 8);
  ASSERT_EQ(P->Parameters[1].size(), 3u);
  for (unsigned K = 0; K < 3; ++K)
    expectRegister(P->Parameters[1][K], IntegerReg, GoAMD64[2 + K], 8 * K, 8);
  ASSERT_EQ(P->Parameters[2].size(), 2u);
  expectRegister(P->Parameters[2][0], IntegerReg, GoAMD64[5], 0, 8);
  expectRegister(P->Parameters[2][1], IntegerReg, GoAMD64[6], 8, 8);
  ASSERT_EQ(P->Parameters[3].size(), 1u);
  expectRegister(P->Parameters[3][0], FloatingReg, x86reg::vectorReg(0), 0, 8);
  EXPECT_FALSE(P->ResultPointer);
}

TEST(SourceParameterPlacement, GoPutsAWholeArgumentOnTheStackAndGoesOn) {
  // Eight words fill RAX to R10; a string needs two registers where one
  // is left, so all of it goes on the stack, past the return address, and
  // the word after it takes R11.  A float still takes X0.
  std::vector<TypeRef> Types(8, intType(8));
  Types.push_back(goString());
  Types.push_back(intType(4));
  Types.push_back(floatType(4));
  const auto P = placeGoParameters(X64, Types);
  ASSERT_TRUE(P);
  ASSERT_EQ(P->Parameters.size(), 11u);
  for (unsigned K = 0; K < 8; ++K)
    expectRegister(P->Parameters[K][0], IntegerReg, GoAMD64[K], 0, 8);
  ASSERT_EQ(P->Parameters[8].size(), 1u);
  expectStack(P->Parameters[8][0], 8, 16);
  expectRegister(P->Parameters[9][0], IntegerReg, GoAMD64[8], 0, 4);
  expectRegister(P->Parameters[10][0], FloatingReg, x86reg::vectorReg(0), 0, 4);
}

TEST(SourceParameterPlacement,
     GoPassesOnlyArraysOfAtMostOneElementInRegisters) {
  // [1]int takes a register, [0]int none, [2]int the stack, which leaves
  // RBX to the int after it; a later stack argument is at its alignment.
  const auto P =
      placeGoParameters(X64, {goArray(intType(8), 1), goArray(intType(8), 0),
                              goArray(NdType::makeInt(1, false), 3), intType(8),
                              goArray(intType(4), 2)});
  ASSERT_TRUE(P);
  ASSERT_EQ(P->Parameters.size(), 5u);
  expectRegister(P->Parameters[0][0], IntegerReg, GoAMD64[0], 0, 8);
  EXPECT_TRUE(P->Parameters[1].empty());
  expectStack(P->Parameters[2][0], 8, 3);
  expectRegister(P->Parameters[3][0], IntegerReg, GoAMD64[1], 0, 8);
  expectStack(P->Parameters[4][0], 12, 8);
}

TEST(SourceParameterPlacement, GoPassesARecordFieldByFieldAndNothingOfAnEmpty) {
  // struct{ b bool; x float64; n int32 } takes RAX, X0 and RBX; struct{}
  // takes nothing; complex128 takes two floating registers.
  const auto P = placeGoParameters(
      X64, {goRecord({NdType::makeInt(1, false), floatType(8), intType(4)}),
            goEmpty(), NdType::makeComplex(8)});
  ASSERT_TRUE(P);
  ASSERT_EQ(P->Parameters.size(), 3u);
  ASSERT_EQ(P->Parameters[0].size(), 3u);
  expectRegister(P->Parameters[0][0], IntegerReg, GoAMD64[0], 0, 1);
  expectRegister(P->Parameters[0][1], FloatingReg, x86reg::vectorReg(0), 8, 8);
  expectRegister(P->Parameters[0][2], IntegerReg, GoAMD64[1], 16, 4);
  EXPECT_TRUE(P->Parameters[1].empty());
  ASSERT_EQ(P->Parameters[2].size(), 2u);
  expectRegister(P->Parameters[2][0], FloatingReg, x86reg::vectorReg(1), 0, 8);
  expectRegister(P->Parameters[2][1], FloatingReg, x86reg::vectorReg(2), 8, 8);
}

TEST(SourceParameterPlacement, GoStopsAtARecordWhoseLayoutIsUnknown) {
  // A record of bytes but no members could be any registers' worth: the
  // places of every argument after it are unknown.
  auto Opaque = std::make_shared<NdType>();
  Opaque->Kind = NdTypeKind::Struct;
  Opaque->Size = 16;
  const auto P = placeGoParameters(X64, {intType(8), Opaque, intType(8)});
  ASSERT_TRUE(P);
  EXPECT_EQ(P->Parameters.size(), 1u);
}

TEST(SourceParameterPlacement, GoUsesItsOwnRegistersOnAArch64AndNoneOnI386) {
  // arm64: R0-R15 and F0-F15, the eighth of each past AAPCS64's.
  std::vector<TypeRef> Types(9, intType(8));
  Types.push_back(floatType(8));
  const auto P = placeGoParameters(Arch::AArch64, Types);
  ASSERT_TRUE(P);
  ASSERT_EQ(P->Parameters.size(), 10u);
  expectRegister(P->Parameters[8][0], IntegerReg, a64reg::X8, 0, 8);
  expectRegister(P->Parameters[9][0], FloatingReg,
                 goFloatArgumentRegisters(Arch::AArch64).front(), 0, 8);
  EXPECT_FALSE(placeGoParameters(Arch::X86, {intType(4)}));
}

TEST(SourceParameterPlacement, SysVPassesIntegersAndFloatsInTheirOwnRegisters) {
  const auto P = place(X64, ELF, floatType(8), {floatType(8), intType(4)});
  ASSERT_EQ(P.Parameters.size(), 2u);
  ASSERT_EQ(P.Parameters[0].size(), 1u);
  expectRegister(P.Parameters[0][0], FloatingReg, floatingRegister(X64, 0), 0,
                 8);
  ASSERT_EQ(P.Parameters[1].size(), 1u);
  expectRegister(P.Parameters[1][0], IntegerReg, integerRegister(X64, ELF, 0),
                 0, 4);
  EXPECT_FALSE(P.ResultPointer);
}

TEST(SourceParameterPlacement, SysVSplitsARecordByItsEightbytes) {
  const auto Mixed =
      record(16, NdRecordPassing::ByValue, {{0, 8, true}, {8, 4, false}}, 8);
  const auto P =
      place(X64, ELF, intType(8), {pairOfLongs(), Mixed, intType(8)});
  ASSERT_EQ(P.Parameters.size(), 3u);
  ASSERT_EQ(P.Parameters[0].size(), 2u);
  expectRegister(P.Parameters[0][0], IntegerReg, integerRegister(X64, ELF, 0),
                 0, 8);
  expectRegister(P.Parameters[0][1], IntegerReg, integerRegister(X64, ELF, 1),
                 8, 8);
  ASSERT_EQ(P.Parameters[1].size(), 2u);
  expectRegister(P.Parameters[1][0], FloatingReg, floatingRegister(X64, 0), 0,
                 8);
  expectRegister(P.Parameters[1][1], IntegerReg, integerRegister(X64, ELF, 2),
                 8, 8);
  expectRegister(P.Parameters[2][0], IntegerReg, integerRegister(X64, ELF, 3),
                 0, 8);
}

TEST(SourceParameterPlacement, SysVPassesAComplexNumberInVectorRegisters) {
  const auto Complex =
      record(16, NdRecordPassing::Complex, {{0, 8, true}, {8, 8, true}}, 8);
  const auto P = place(X64, ELF, floatType(8), {Complex, intType(4)});
  ASSERT_EQ(P.Parameters.size(), 2u);
  expectRegister(P.Parameters[0][0], FloatingReg, floatingRegister(X64, 0), 0,
                 8);
  expectRegister(P.Parameters[0][1], FloatingReg, floatingRegister(X64, 1), 8,
                 8);
  expectRegister(P.Parameters[1][0], IntegerReg, integerRegister(X64, ELF, 0),
                 0, 4);

  // A complex long double comes back in x87 registers, not through memory.
  const auto Wide =
      record(32, NdRecordPassing::Complex, {{0, 16, true}, {16, 16, true}}, 16);
  EXPECT_FALSE(place(X64, ELF, Wide, {intType(4)}).ResultPointer);
}

TEST(SourceParameterPlacement, SysVReturnsALargeRecordThroughTheFirstRegister) {
  const auto Large = record(24, NdRecordPassing::ByValue,
                            {{0, 8, false}, {8, 8, false}, {16, 8, false}}, 8);
  const auto P = place(X64, ELF, Large, {intType(8)});
  ASSERT_TRUE(P.ResultPointer);
  EXPECT_EQ(P.ResultPointer->RegisterOffset, integerRegister(X64, ELF, 0));
  ASSERT_EQ(P.Parameters.size(), 1u);
  expectRegister(P.Parameters[0][0], IntegerReg, integerRegister(X64, ELF, 1),
                 0, 8);

  // A class C++ passes by reference is returned through memory too.
  const auto Class = pairOfLongs(NdRecordPassing::ByReference);
  EXPECT_TRUE(place(X64, ELF, Class, {intType(8)}).ResultPointer);
}

TEST(SourceParameterPlacement, SysVPassesMemoryRecordsOnTheStack) {
  const auto Large = record(24, NdRecordPassing::ByValue,
                            {{0, 8, false}, {8, 8, false}, {16, 8, false}}, 8);
  std::vector<TypeRef> Params(6, intType(8));
  Params.push_back(intType(8));
  Params.push_back(Large);
  Params.push_back(intType(4));
  const auto P = place(X64, ELF, intType(8), Params);
  ASSERT_EQ(P.Parameters.size(), 9u);
  const int64_t Base = stackBase(X64, ELF);
  expectStack(P.Parameters[6][0], Base, 8);
  expectStack(P.Parameters[7][0], Base + 8, 24);
  expectStack(P.Parameters[8][0], Base + 32, 4);
}

TEST(SourceParameterPlacement, SysVPassesAClassByReferenceAsAnAddress) {
  const auto P = place(X64, ELF, intType(4),
                       {pairOfLongs(NdRecordPassing::ByReference), intType(4)});
  ASSERT_EQ(P.Parameters.size(), 2u);
  expectRegister(P.Parameters[0][0], IntegerReg, integerRegister(X64, ELF, 0),
                 0, 8, /*Indirect=*/true);
  expectRegister(P.Parameters[1][0], IntegerReg, integerRegister(X64, ELF, 1),
                 0, 4);
}

TEST(SourceParameterPlacement, SysVStopsWhereTheRulesAreUnsure) {
  // A record whose passing the source does not say.
  auto P =
      place(X64, ELF, intType(4),
            {intType(4), pairOfLongs(NdRecordPassing::Unknown), intType(4)});
  EXPECT_EQ(P.Parameters.size(), 1u);
  // A record without its layout.
  P = place(X64, ELF, intType(4),
            {intType(4), record(16, NdRecordPassing::ByValue, {}, 8)});
  EXPECT_EQ(P.Parameters.size(), 1u);
  // 16 integer bytes are __int128 or _BitInt(128); 16 floating bytes an x87
  // long double or a __float128.
  EXPECT_TRUE(place(X64, ELF, intType(4), {intType(16)}).Parameters.empty());
  EXPECT_TRUE(place(X64, ELF, intType(4), {floatType(16)}).Parameters.empty());
  // A memory record without a known alignment has no certain slot.
  std::vector<TypeRef> Params(6, intType(8));
  Params.push_back(record(24, NdRecordPassing::ByValue,
                          {{0, 8, false}, {8, 8, false}, {16, 8, false}}, 0));
  EXPECT_EQ(place(X64, ELF, intType(4), Params).Parameters.size(), 6u);
  // A result whose passing is unknown leaves every register in doubt.
  P = place(X64, ELF, pairOfLongs(NdRecordPassing::Unknown), {intType(4)});
  EXPECT_TRUE(P.Parameters.empty());
  EXPECT_FALSE(P.ResultPointer);
}

TEST(SourceParameterPlacement, Win64PassesEachParameterByPosition) {
  constexpr BinaryFormat COFF = BinaryFormat::COFF;
  const auto Odd = record(12, NdRecordPassing::Microsoft, {}, 0);
  const auto Small = record(8, NdRecordPassing::Microsoft, {}, 0);
  const auto P = place(X64, COFF, intType(4),
                       {floatType(8), intType(4), Odd, Small, intType(8)});
  ASSERT_EQ(P.Parameters.size(), 5u);
  expectRegister(P.Parameters[0][0], FloatingReg, floatingRegister(X64, 0), 0,
                 8);
  expectRegister(P.Parameters[1][0], IntegerReg, integerRegister(X64, COFF, 1),
                 0, 4);
  expectRegister(P.Parameters[2][0], IntegerReg, integerRegister(X64, COFF, 2),
                 0, 8, /*Indirect=*/true);
  // Its bytes or, for a class, an address; the position is the same.
  expectRegister(P.Parameters[3][0], IntegerReg, integerRegister(X64, COFF, 3),
                 0, 8);
  expectStack(P.Parameters[4][0], stackBase(X64, COFF), 8);

  // A 16-byte record result takes the first position.
  const auto R = place(X64, COFF, pairOfLongs(), {intType(4)});
  ASSERT_TRUE(R.ResultPointer);
  EXPECT_EQ(R.ResultPointer->RegisterOffset, integerRegister(X64, COFF, 0));
  expectRegister(R.Parameters[0][0], IntegerReg, integerRegister(X64, COFF, 1),
                 0, 4);
  // A small class may come back through memory whatever its size.
  const auto Doubt = place(X64, COFF, Small, {intType(4)});
  EXPECT_TRUE(Doubt.Parameters.empty());
  EXPECT_FALSE(Doubt.ResultPointer);
}

TEST(SourceParameterPlacement, AAPCS64UsesHomogeneousAggregatesAndPairs) {
  constexpr Arch A64 = Arch::AArch64;
  const auto Floats = record(12, NdRecordPassing::ByValue,
                             {{0, 4, true}, {4, 4, true}, {8, 4, true}}, 4);
  const auto Large = record(24, NdRecordPassing::ByValue,
                            {{0, 8, false}, {8, 8, false}, {16, 8, false}}, 8);
  const auto P =
      place(A64, ELF, intType(4), {intType(4), Floats, intType(16), Large});
  ASSERT_EQ(P.Parameters.size(), 4u);
  expectRegister(P.Parameters[0][0], IntegerReg, integerRegister(A64, ELF, 0),
                 0, 4);
  ASSERT_EQ(P.Parameters[1].size(), 3u);
  for (size_t I = 0; I < 3; ++I)
    expectRegister(P.Parameters[1][I], FloatingReg, floatingRegister(A64, I),
                   static_cast<uint16_t>(4 * I), 4);
  // A 128-bit integer starts at an even register.
  expectRegister(P.Parameters[2][0], IntegerReg, integerRegister(A64, ELF, 2),
                 0, 8);
  expectRegister(P.Parameters[2][1], IntegerReg, integerRegister(A64, ELF, 3),
                 8, 8);
  expectRegister(P.Parameters[3][0], IntegerReg, integerRegister(A64, ELF, 4),
                 0, 8, /*Indirect=*/true);
}

TEST(SourceParameterPlacement, DarwinWideArgumentsStartAtOddRegisters) {
  const auto WideRecord =
      record(kAArch64WideIntegerBytes, NdRecordPassing::ByValue,
             {{0, kAArch64IntegerBytes, false},
              {kAArch64IntegerBytes, kAArch64IntegerBytes, false}},
             kAArch64WideIntegerBytes);
  for (const auto Format :
       {BinaryFormat::MachO, BinaryFormat::ELF, BinaryFormat::COFF})
    for (const auto Wide : {intType(kAArch64WideIntegerBytes), WideRecord})
      for (unsigned Prefix = 0; Prefix < kAArch64ArgumentRegisters; ++Prefix) {
        std::vector<TypeRef> Params(Prefix, intType(kAArch64IntegerBytes));
        Params.push_back(Wide);
        Params.push_back(intType(kAArch64IntegerBytes));
        const auto P =
            place(Arch::AArch64, Format, intType(kAArch64IntegerBytes), Params);
        const unsigned First = Format == BinaryFormat::MachO
                                   ? Prefix
                                   : (Prefix + 1) /
                                         kAArch64WideIntegerRegisters *
                                         kAArch64WideIntegerRegisters;
        if (First + kAArch64WideIntegerRegisters > kAArch64ArgumentRegisters) {
          ASSERT_EQ(P.Parameters.size(), Params.size());
          ASSERT_EQ(P.Parameters[Prefix].size(), 1u);
          expectStack(P.Parameters[Prefix][0], 0, kAArch64WideIntegerBytes);
          expectStack(P.Parameters.back()[0], kAArch64WideIntegerBytes,
                      kAArch64IntegerBytes);
        } else {
          ASSERT_EQ(P.Parameters.size(), Params.size());
          ASSERT_EQ(P.Parameters[Prefix].size(), kAArch64WideIntegerRegisters);
          for (unsigned I = 0; I < kAArch64WideIntegerRegisters; ++I)
            expectRegister(P.Parameters[Prefix][I], IntegerReg,
                           integerRegister(Arch::AArch64, Format, First + I),
                           I * kAArch64IntegerBytes, kAArch64IntegerBytes);
        }
      }
}

TEST(SourceParameterPlacement, DarwinWideScalarSpillsKeepSixteenByteAlignment) {
  struct Spill {
    uint16_t Bytes;
    int64_t Offset;
  };
  const Spill Spills[] = {
#define SOURCE_PARAMETER_WIDE_SPILL(Bytes, Offset) {Bytes, Offset},
#include "SourceParameterPlacementFixtures.def"
  };
  std::vector<TypeRef> Params(kAArch64ArgumentRegisters,
                              intType(kAArch64IntegerBytes));
  for (const auto &S : Spills)
    Params.push_back(intType(S.Bytes));
  const auto P = place(Arch::AArch64, BinaryFormat::MachO,
                       intType(kAArch64IntegerBytes), Params);
  ASSERT_EQ(P.Parameters.size(), Params.size());
  for (unsigned I = 0; I < std::size(Spills); ++I) {
    ASSERT_EQ(P.Parameters[kAArch64ArgumentRegisters + I].size(), 1u);
    expectStack(P.Parameters[kAArch64ArgumentRegisters + I][0],
                Spills[I].Offset, Spills[I].Bytes);
  }
}

TEST(SourceParameterPlacement, AAPCS64KeepsTheResultPointerApartFromArguments) {
  constexpr Arch A64 = Arch::AArch64;
  const auto Large = record(24, NdRecordPassing::ByValue,
                            {{0, 8, false}, {8, 8, false}, {16, 8, false}}, 8);
  const auto Floating = record(24, NdRecordPassing::ByValue,
                               {{0, 8, true}, {8, 8, true}, {16, 8, true}}, 8);
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
    const auto P = place(A64, Format, Large, {intType(8)});
    ASSERT_TRUE(P.ResultPointer);
    EXPECT_EQ(P.ResultPointer->RegisterOffset,
              getTargetRegInfo(A64).indirectResultReg());
    expectRegister(P.Parameters[0][0], IntegerReg,
                   integerRegister(A64, Format, 0), 0, 8);
    EXPECT_FALSE(place(A64, Format, Floating, {}).ResultPointer);
    EXPECT_FALSE(
        place(A64, Format, record(24, NdRecordPassing::Unknown, {}, 8), {})
            .ResultPointer);
    EXPECT_TRUE(
        place(A64, Format, pairOfLongs(NdRecordPassing::ByReference), {})
            .ResultPointer);
  }
}

TEST(SourceParameterPlacement, I386PassesEverythingOnTheStack) {
  constexpr Arch X86 = Arch::X86;
  const int64_t Base = stackBase(X86, ELF);
  auto P = place(X86, ELF, intType(4), {floatType(8), intType(4)});
  ASSERT_EQ(P.Parameters.size(), 2u);
  expectStack(P.Parameters[0][0], Base, 8);
  expectStack(P.Parameters[1][0], Base + 8, 4);

  // Linux returns every record through a pointer pushed first.
  const auto Small =
      record(8, NdRecordPassing::ByValue, {{0, 4, false}, {4, 4, false}}, 4);
  P = place(X86, ELF, Small, {intType(4)});
  ASSERT_TRUE(P.ResultPointer);
  EXPECT_EQ(P.ResultPointer->EntryStackOffset, Base);
  expectStack(P.Parameters[0][0], Base + 4, 4);

  // The Microsoft C++ ABI passes every record as its bytes, so one from a
  // PDB has its slot; a class whose passing is unknown does not.
  constexpr BinaryFormat COFF = BinaryFormat::COFF;
  P = place(X86, COFF, intType(4),
            {record(8, NdRecordPassing::Microsoft, {}, 0), intType(4)});
  ASSERT_EQ(P.Parameters.size(), 2u);
  expectStack(P.Parameters[1][0], stackBase(X86, COFF) + 8, 4);
  EXPECT_TRUE(place(X86, COFF, intType(4),
                    {record(8, NdRecordPassing::Unknown, {}, 0), intType(4)})
                  .Parameters.empty());
  // As a small result it may be a class returned through memory.
  EXPECT_TRUE(place(X86, COFF, record(8, NdRecordPassing::Microsoft, {}, 0),
                    {intType(4)})
                  .Parameters.empty());
}

TEST(SourceParameterPlacement,
     MIPSHardFloatUsesSharedPositionsAndAlignedPairs) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL,
                 Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    const bool Wide = isMIPS64(A), Little = archLittleEndian(A);
    const auto Prefix =
        place(A, ELF, floatType(8), {floatType(4), floatType(8), intType(4)});
    ASSERT_EQ(Prefix.Parameters.size(), 3u);
    expectRegister(Prefix.Parameters[0][0], FloatingReg, mipsreg::w(12), 0, 4);
    expectRegister(Prefix.Parameters[1][0], FloatingReg,
                   mipsreg::w(Wide ? 13 : 14), 0, 8);
    if (Wide)
      expectRegister(Prefix.Parameters[2][0], IntegerReg,
                     integerRegister(A, ELF, 2), 0, 4);
    else
      expectStack(Prefix.Parameters[2][0], 16, 4);

    const std::vector<TypeRef> Types{intType(4), floatType(8), floatType(4)};
    const auto Mixed = place(A, ELF, floatType(8), Types);
    ASSERT_EQ(Mixed.Parameters.size(), Types.size());
    if (Wide) {
      expectRegister(Mixed.Parameters[1][0], FloatingReg, mipsreg::w(13), 0, 8);
      expectRegister(Mixed.Parameters[2][0], FloatingReg, mipsreg::w(14), 0, 4);
    } else {
      ASSERT_EQ(Mixed.Parameters[1].size(), 2u);
      expectRegister(Mixed.Parameters[1][0], IntegerReg,
                     integerRegister(A, ELF, 2), Little ? 0 : 4, 4);
      expectRegister(Mixed.Parameters[1][1], IntegerReg,
                     integerRegister(A, ELF, 3), Little ? 4 : 0, 4);
      expectStack(Mixed.Parameters[2][0], 16, 4);
    }
    const auto Signature = floatingCallArguments(A, ELF, floatType(8), Types);
    ASSERT_TRUE(Signature);
    const auto Restored = floatingCallTypes(A, ELF, *Signature);
    ASSERT_TRUE(Restored);
    ASSERT_EQ(Restored->Parameters.size(), Types.size());
    for (size_t I = 0; I < Types.size(); ++I) {
      EXPECT_EQ(Restored->Parameters[I]->Kind, Types[I]->Kind);
      EXPECT_EQ(Restored->Parameters[I]->Size, Types[I]->Size);
    }
    auto Invalid = *Signature;
    Invalid.Scalars[1].Register += 8;
    EXPECT_FALSE(floatingCallTypes(A, ELF, Invalid));

    std::vector<TypeRef> Overflow(Wide ? 8 : 4, intType(4));
    Overflow.push_back(floatType(4));
    Overflow.push_back(intType(4));
    const auto Stack = place(A, ELF, floatType(4), Overflow);
    ASSERT_EQ(Stack.Parameters.size(), Overflow.size());
    expectStack(Stack.Parameters[Overflow.size() - 2][0], Wide ? 0 : 16, 4);
    expectStack(Stack.Parameters.back()[0], Wide ? (Little ? 8 : 12) : 20, 4);
    EXPECT_TRUE(place(A, ELF, floatType(4), {floatType(2)}).Parameters.empty());
  }
}

TEST(SourceParameterPlacement, MIPSScalarOnlyCallsKeepCompleteSignatures) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL,
                 Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto &TRI = getTargetRegInfo(A);
    const auto Pointer = NdType::makePtr();
    Pointer->Size = TRI.PointerSize;
    for (const auto &Return :
         {NdType::makeVoid(), intType(1), NdType::makeInt(4, false),
          intType(2 * TRI.FullRegWidth), Pointer}) {
      for (const auto &Parameters :
           {std::vector<TypeRef>{},
            std::vector<TypeRef>{intType(1), intType(8), Pointer}}) {
        const auto Bound = floatingCallArguments(A, ELF, Return, Parameters);
        ASSERT_TRUE(Bound);
        EXPECT_EQ(Bound->ReturnKind, Return->Kind);
        EXPECT_EQ(Bound->ReturnBytes, Return->Size);
        EXPECT_EQ(Bound->SignedResult,
                  Return->Kind == NdTypeKind::Int && Return->IsSigned);
        ASSERT_EQ(Bound->Scalars.size(), Parameters.size());
        const auto Restored = floatingCallTypes(A, ELF, *Bound);
        ASSERT_TRUE(Restored);
        ASSERT_EQ(Restored->Parameters.size(), Parameters.size());
        for (size_t I = 0; I < Parameters.size(); ++I) {
          EXPECT_EQ(Restored->Parameters[I]->Kind, Parameters[I]->Kind);
          EXPECT_EQ(Restored->Parameters[I]->Size, Parameters[I]->Size);
          EXPECT_EQ(Restored->Parameters[I]->IsSigned, Parameters[I]->IsSigned);
        }
      }
    }
    const auto WrongPointer = NdType::makePtr();
    WrongPointer->Size = TRI.PointerSize == 4 ? 8 : 4;
    for (const auto &Unsupported :
         {TypeRef(), NdType::makeVoid(), intType(3), WrongPointer})
      EXPECT_FALSE(floatingCallArguments(A, ELF, intType(4), {Unsupported}));
    EXPECT_FALSE(floatingCallArguments(A, ELF, WrongPointer, {}));
    EXPECT_FALSE(floatingCallArguments(A, ELF, TypeRef(), {}));
    EXPECT_FALSE(floatingCallArguments(A, ELF, intType(3), {}));
  }
}

TEST(SourceParameterPlacement, MIPSWideComplexResultsKeepScalarPositions) {
  for (const Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    for (const uint16_t Bytes : {4, 8}) {
      SCOPED_TRACE(getArchName(A));
      SCOPED_TRACE(Bytes);
      const auto Result = NdType::makeComplex(Bytes);
      std::vector<TypeRef> Parameters(9, floatType(Bytes));
      const auto Placement = place(A, ELF, Result, Parameters);
      EXPECT_FALSE(Placement.ResultPointer);
      ASSERT_EQ(Placement.Parameters.size(), Parameters.size());
      for (unsigned I = 0; I != 8; ++I) {
        ASSERT_EQ(Placement.Parameters[I].size(), 1u);
        expectRegister(Placement.Parameters[I][0], FloatingReg,
                       mipsreg::w(12 + I), 0, Bytes);
      }
      ASSERT_EQ(Placement.Parameters.back().size(), 1u);
      expectStack(Placement.Parameters.back()[0], 0, Bytes);
      const auto Bound = floatingCallArguments(A, ELF, Result, Parameters);
      ASSERT_TRUE(Bound);
      EXPECT_TRUE(Bound->ReturnComplex);
      EXPECT_EQ(Bound->ReturnBytes, 2 * Bytes);
      EXPECT_EQ(Bound->ReturnElements, 2u);
      const auto Restored = floatingCallTypes(A, ELF, *Bound);
      ASSERT_TRUE(Restored);
      EXPECT_TRUE(equalSourceTypes(Restored->Result, Result));
      ASSERT_EQ(Restored->Parameters.size(), Parameters.size());
      for (const auto &Parameter : Restored->Parameters) {
        EXPECT_EQ(Parameter->Kind, NdTypeKind::Float);
        EXPECT_EQ(Parameter->Size, Bytes);
      }
    }
  }
}

TEST(SourceParameterPlacement, MIPS16BodyAndClassicStubHaveDistinctCarriers) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    const bool Little = archLittleEndian(A);
    const std::vector<TypeRef> Types{floatType(4), floatType(8), floatType(4)};
    const auto Body =
        placeSourceParameters(A, ELF, intType(4), Types, false, std::nullopt,
                              InstructionMode::MIPS16);
    ASSERT_TRUE(Body);
    ASSERT_EQ(Body->Parameters.size(), 3u);
    expectRegister(Body->Parameters[0][0], IntegerReg, mipsreg::r(4), 0, 4);
    ASSERT_EQ(Body->Parameters[1].size(), 2u);
    expectRegister(Body->Parameters[1][0], IntegerReg, mipsreg::r(6),
                   Little ? 0 : 4, 4);
    expectRegister(Body->Parameters[1][1], IntegerReg, mipsreg::r(7),
                   Little ? 4 : 0, 4);
    expectStack(Body->Parameters[2][0], 16, 4);
    const auto Bound = floatingCallArguments(
        A, ELF, intType(4), Types, std::nullopt, InstructionMode::MIPS16);
    ASSERT_TRUE(Bound);
    EXPECT_TRUE(Bound->MIPS16Parameters);
    for (unsigned Bytes : {4u, 8u}) {
      const auto Floating =
          floatingCallArguments(A, ELF, floatType(Bytes), Types, std::nullopt,
                                InstructionMode::MIPS16);
      ASSERT_TRUE(Floating);
      EXPECT_TRUE(Floating->MIPS16Parameters);
      EXPECT_EQ(Floating->ReturnKind, NdTypeKind::Float);
      EXPECT_EQ(Floating->ReturnBytes, Bytes);
      EXPECT_EQ(Floating->Scalars, Bound->Scalars);
      EXPECT_TRUE(floatingCallTypes(A, ELF, *Floating));
    }
    EXPECT_EQ(Bound->Scalars[1].Bytes, 8u);
    EXPECT_EQ(Bound->Scalars[1].Register, mipsreg::r(6));
    EXPECT_TRUE(floatingCallTypes(A, ELF, *Bound));
    auto Altered = *Bound;
    Altered.MIPS16Parameters = false;
    EXPECT_FALSE(floatingCallTypes(A, ELF, Altered));
    for (InstructionMode Mode :
         {InstructionMode::Default, InstructionMode::MIPSClassic,
          InstructionMode::MicroMIPS}) {
      const auto Stub =
          floatingCallArguments(A, ELF, intType(4), Types, std::nullopt, Mode);
      ASSERT_TRUE(Stub);
      EXPECT_FALSE(Stub->MIPS16Parameters);
      EXPECT_EQ(Stub->Scalars[0].Register, mipsreg::w(12));
      EXPECT_EQ(Stub->Scalars[1].Register, mipsreg::w(14));
      EXPECT_TRUE(floatingCallTypes(A, ELF, *Stub));
    }
  }
  EXPECT_FALSE(floatingCallArguments(Arch::MIPS64, ELF, intType(4),
                                     {floatType(4)}, std::nullopt,
                                     InstructionMode::MIPS16));
}

TEST(SourceParameterPlacement,
     MIPSVariadicFloatingCallsKeepTheirNamedBoundary) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    const auto &TRI = getTargetRegInfo(A);
    const bool Wide = isMIPS64(A);
    const auto FP = floatType(8);
    const std::vector<TypeRef> Actual{FP, FP, intType(4)};
    for (const uint16_t Bytes : {1u, 2u, 4u, 8u, 2u * TRI.FullRegWidth}) {
      const auto Bound =
          floatingCallArguments(A, ELF, intType(Bytes), Actual, 1);
      ASSERT_TRUE(Bound);
      ASSERT_TRUE(floatingCallTypes(A, ELF, *Bound));
      EXPECT_EQ(Bound->Scalars[0].Register,
                Wide ? mipsreg::w(12) : mipsreg::r(4));
      EXPECT_EQ(Bound->Scalars[1].Register, mipsreg::r(Wide ? 5 : 6));
      EXPECT_EQ(Bound->Scalars[2].Kind,
                Wide ? IntegerReg : SourceABICarrierKind::Stack);
    }
    EXPECT_EQ(TRI.PointerSize, Wide && !isMIPSN32(A) ? 8 : 4);
    EXPECT_EQ(TRI.integerArgumentLayout(ELF).SlotBytes, Wide ? 8 : 4);
    EXPECT_FALSE(floatingCallArguments(A, ELF, FP, {FP, floatType(4)}, 1));
    EXPECT_FALSE(floatingCallArguments(A, ELF, FP, {FP, intType(2)}, 1));
    EXPECT_FALSE(floatingCallArguments(A, ELF, FP, Actual, 4));
  }
}

TEST(SourceParameterPlacement, MIPSSavedFPRsPreserveOnlyTheScalarView) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL,
                 Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    const auto &TRI = getTargetRegInfo(A);
    for (unsigned R = 0; R < 32; ++R) {
      const bool Saved =
          isMIPS64(A) && !isMIPSN32(A) ? R >= 24 : R >= 20 && R % 2 == 0;
      EXPECT_EQ(TRI.isCallPreserved(mipsreg::w(R), 8, ELF), Saved);
      EXPECT_FALSE(TRI.isCallPreserved(mipsreg::w(R), 16, ELF));
      EXPECT_EQ(TRI.callPreservedPrefixSize(mipsreg::w(R), 16, ELF),
                Saved ? 8 : 0);
    }
  }
}

} // namespace
