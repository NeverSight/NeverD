//===- SBFCheckedInputContextTests.cpp - Checked ABIv1 facts -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SBFCallXMemoryEffects.h"
#include "SBFCompletedAccountArray.h"
#include "SBFSolanaTestsDetail.h"
#include "gtest/gtest.h"

#include "neverd/sbf/analysis/SBFCallXContexts.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFInterpreter.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"
#include "neverd/sbf/runtime/SBFVMConfig.h"
#include "neverd/sbf/solana/SBFSerializedInput.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace neverd::sbf {
namespace {

using test::encode;

TEST(SBFCallXContexts, CountWordWriteFootprintUsesFirstEightBytes) {
  StoredRegisterMemory Facts;
  const auto MayWrite = [&](RegisterValue Base, int64_t Offset, uint64_t Size) {
    return callx_detail::mayWriteInputCountWord(ProvenValueSet(Base), Offset,
                                                Size, Facts);
  };
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::Constant, kInputStart}, 7, 1));
  EXPECT_FALSE(MayWrite({RegisterValue::Kind::Constant, kInputStart}, 8, 1));
  EXPECT_FALSE(MayWrite({RegisterValue::Kind::Constant, kInputStart}, 88, 8));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::Constant, kInputStart - 8}, 0, 9));
  EXPECT_TRUE(MayWrite({}, 0, 8));
  EXPECT_FALSE(MayWrite({}, 0, 0));
}

TEST(SBFCallXContexts, HeapWriteFootprintRejectsUnknownAndWrappedAddresses) {
  StoredRegisterMemory Facts;
  const auto MayWrite = [&](RegisterValue Base, int64_t Offset, uint64_t Size) {
    return callx_detail::mayWriteHeapRegion(ProvenValueSet(Base), Offset, Size,
                                            Facts);
  };
  EXPECT_FALSE(MayWrite({RegisterValue::Kind::Constant, kInputStart}, 0, 8));
  EXPECT_FALSE(
      MayWrite({RegisterValue::Kind::Constant, kStackStart + 64}, 0, 8));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::Constant, kHeapStart + 8}, 0, 8));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::Constant, kHeapStart - 1}, 0, 2));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::Constant, UINT64_MAX}, 1, 8));
  EXPECT_TRUE(MayWrite({}, 0, 8));
  EXPECT_FALSE(MayWrite({}, 0, 0));
}

TEST(SBFCallXContexts, CompletedArrayKeepsOnlyConditionalFreshAllocations) {
  using callx_detail::CompletedArrayPrefix;
  CompletedArrayPrefix Left;
  Left.HeapBelowArray = true;
  Left.Allocation = CompletedArrayPrefix::AllocationBelowArray{{11}, 0, 40};
  CompletedArrayPrefix Right;
  Right.HeapBelowArray = true;
  Right.Allocation = CompletedArrayPrefix::AllocationBelowArray{{22}, 0, 24};
  const std::vector<uint64_t> LeftDefined{11};
  const std::vector<uint64_t> RightDefined{22};
  Left.meet(Right, LeftDefined, RightDefined);
  EXPECT_TRUE(Left.writeInsideAllocation(
      RegisterValue{RegisterValue::Kind::SymbolicAddress, 11}, 0, 40));
  EXPECT_TRUE(Left.writeInsideAllocation(
      RegisterValue{RegisterValue::Kind::SymbolicAddress, 22}, 0, 24));
  EXPECT_FALSE(Left.writeInsideAllocation(
      RegisterValue{RegisterValue::Kind::SymbolicAddress, 22}, 0, 25));

  CompletedArrayPrefix Reused;
  Reused.HeapBelowArray = true;
  Reused.Allocation = CompletedArrayPrefix::AllocationBelowArray{{11}, 0, 40};
  CompletedArrayPrefix Uncertified;
  Uncertified.HeapBelowArray = true;
  Reused.meet(Uncertified, LeftDefined, LeftDefined);
  EXPECT_FALSE(Reused.writeInsideAllocation(
      RegisterValue{RegisterValue::Kind::SymbolicAddress, 11}, 0, 1));
}

TEST(SBFCallXContexts, CompletedArrayKeepsOnlyFreshCaptureRecordMarkers) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue LeftCell{RegisterValue::Kind::SymbolicAddress, 11, 176};
  const RegisterValue RightCell{RegisterValue::Kind::SymbolicAddress, 22, 176};
  const RegisterValue Marker{RegisterValue::Kind::Constant, 11, 1};
  auto Addresses = std::make_shared<SymbolicAddressSpace>(23);
  (*Addresses)[11] = {kHeapStart + 8, kHeapStart + 4096};
  (*Addresses)[22] = {kHeapStart + 8, kHeapStart + 4096};
  CompletedArrayPrefix Left, Right;
  Left.HeapBelowArray = Right.HeapBelowArray = true;
  Left.SavedAllocations = {{11, 0, 184}};
  Right.SavedAllocations = {{22, 0, 184}};
  Left.Cells.setSymbolicAddresses(Addresses);
  Right.Cells.setSymbolicAddresses(Addresses);
  Left.Cells.writeValues(LeftCell, Marker);
  Right.Cells.writeValues(RightCell, Marker);
  ASSERT_EQ(Left.Cells.readValues(LeftCell).singleton(), Marker);
  ASSERT_EQ(Right.Cells.readValues(RightCell).singleton(), Marker);
  Left.meet(Right, {11}, {22});
  EXPECT_EQ(Left.Cells.readValues(LeftCell).singleton(), Marker);
  EXPECT_EQ(Left.Cells.readValues(RightCell).singleton(), Marker);

  CompletedArrayPrefix Reused, Missing;
  Reused.Cells.setSymbolicAddresses(Addresses);
  Missing.Cells.setSymbolicAddresses(Addresses);
  Reused.Cells.writeValues(LeftCell, Marker);
  Reused.meet(Missing, {11}, {11});
  EXPECT_TRUE(Reused.Cells.readValues(LeftCell).unknown());
}

TEST(SBFCallXContexts, NonemptyArrayBaseIdentitySurvivesOnlyFreshPathJoin) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue Base{RegisterValue::Kind::SymbolicAddress, 11, 0};
  CompletedArrayPrefix Nonempty;
  Nonempty.NonemptyArrayBases = {11};
  CompletedArrayPrefix Empty;
  Nonempty.meet(Empty, {11}, {});
  EXPECT_TRUE(Nonempty.isNonemptyArrayBase(Base));
  EXPECT_FALSE(Nonempty.isNonemptyArrayBase(
      {RegisterValue::Kind::SymbolicAddress, 12, 0}));
  EXPECT_FALSE(Nonempty.isNonemptyArrayBase(
      {RegisterValue::Kind::SymbolicAddress, 11, 48}));

  CompletedArrayPrefix Reused;
  Reused.NonemptyArrayBases = {11};
  Reused.meet(Empty, {11}, {11});
  EXPECT_FALSE(Reused.isNonemptyArrayBase(Base));
}

TEST(SBFCallXContexts, SavedBumpExtentSeparatesLaterBumpWrites) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue Old{RegisterValue::Kind::SymbolicAddress, 11, 0};
  const RegisterValue New{RegisterValue::Kind::SymbolicAddress, 22, 0};
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{{11}, 0, 624};
  Prefix.saveAllocation();
  Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{{22}, 0, 20};
  EXPECT_TRUE(Prefix.writeInsideCurrentAllocation(New, 0, 8));
  EXPECT_TRUE(Prefix.writeInsideAllocation(Old, 0, 8));
  EXPECT_TRUE(Prefix.savedCellAboveCurrentAllocation(Old, 8));
  EXPECT_TRUE(Prefix.savedCellAboveCurrentAllocation(
      {RegisterValue::Kind::SymbolicAddress, 11, 616}, 8));
  EXPECT_FALSE(Prefix.savedCellAboveCurrentAllocation(
      {RegisterValue::Kind::SymbolicAddress, 11, 617}, 8));
  EXPECT_FALSE(Prefix.savedCellAboveCurrentAllocation(
      {RegisterValue::Kind::SymbolicAddress, 11, -1}, 8));
  EXPECT_FALSE(Prefix.savedCellAboveCurrentAllocation(New, 8));
  EXPECT_FALSE(Prefix.writeInsideAllocation(Old, 617, 8));
  Prefix.HeapBelowArray = false;
  EXPECT_FALSE(Prefix.writeInsideAllocation(Old, 0, 8));
  EXPECT_FALSE(Prefix.savedCellAboveCurrentAllocation(Old, 8));
  Prefix.HeapBelowArray = true;
  Prefix.clearAllocations();
  EXPECT_FALSE(Prefix.savedCellAboveCurrentAllocation(Old, 8));
}

TEST(SBFCallXContexts, CheckedBumpOrderProtectsEarlierPointerField) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue Old{RegisterValue::Kind::SymbolicAddress, 11, 0};
  const RegisterValue New{RegisterValue::Kind::SymbolicAddress, 22, 0};
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{{11}, 0, 624};
  StoredRegisterMemory Facts;
  Facts.writeValues(Old,
                    RegisterValue{RegisterValue::Kind::SymbolicAddress, 77, 0});
  const auto Earlier = Prefix.pointerBearingAllocations(Facts);
  ASSERT_EQ(Earlier, (std::vector<std::pair<uint64_t, int64_t>>{{11, 0}}));
  Prefix.saveAllocation();
  Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{{22}, 0, 160};
  Prefix.rememberAllocationOrder(22, 0, Earlier);
  EXPECT_TRUE(Prefix.writeInLaterAllocation(New, 0, 8, Old, 8));
  EXPECT_TRUE(Prefix.writeInLaterAllocation(New, 152, 8, Old, 8));
  EXPECT_FALSE(Prefix.writeInLaterAllocation(New, 153, 8, Old, 8));
  EXPECT_FALSE(Prefix.writeInLaterAllocation(
      New, 0, 8, {RegisterValue::Kind::SymbolicAddress, 11, 617}, 8));

  auto Unproved = Prefix;
  Unproved.AllocationOrders.clear();
  EXPECT_FALSE(Unproved.writeInLaterAllocation(New, 0, 8, Old, 8));
  auto Joined = Prefix;
  Joined.meet(Unproved, {22}, {22});
  EXPECT_FALSE(Joined.writeInLaterAllocation(New, 0, 8, Old, 8));
  Prefix.HeapBelowArray = false;
  EXPECT_FALSE(Prefix.writeInLaterAllocation(New, 0, 8, Old, 8));
}

TEST(SBFCallXContexts, LowerSavedBoundProtectsItsOwnAndEarlierCells) {
  using callx_detail::CompletedArrayPrefix;
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  Prefix.SavedAllocations = {{11, 0, 624}, {22, 0, 184}};
  Prefix.AllocationOrders = {{22, 0, 11, 0}};
  const RegisterValue Earlier{RegisterValue::Kind::SymbolicAddress, 11, 616};
  const RegisterValue Bound{RegisterValue::Kind::SymbolicAddress, 22, 176};
  EXPECT_TRUE(Prefix.savedAllocationBelow(22, 11));
  EXPECT_TRUE(Prefix.writeBelowSavedAllocationCell(22, Bound, 8));
  EXPECT_TRUE(Prefix.writeBelowSavedAllocationCell(22, Earlier, 8));
  EXPECT_FALSE(Prefix.writeBelowSavedAllocationCell(
      22, {RegisterValue::Kind::SymbolicAddress, 11, 617}, 8));
  EXPECT_FALSE(Prefix.writeBelowSavedAllocationCell(
      11, {RegisterValue::Kind::SymbolicAddress, 22, 176}, 8));
  Prefix.AllocationOrders.clear();
  EXPECT_FALSE(Prefix.writeBelowSavedAllocationCell(22, Earlier, 8));
  Prefix.AllocationOrders = {{22, 0, 11, 0}};
  Prefix.SavedAllocations.push_back({22, 8, 184});
  EXPECT_FALSE(Prefix.writeBelowSavedAllocationCell(22, Bound, 8));
  Prefix.SavedAllocations.pop_back();
  Prefix.HeapBelowArray = false;
  EXPECT_FALSE(Prefix.writeBelowSavedAllocationCell(22, Bound, 8));
}

TEST(SBFCallXContexts, SavedBoundRequiresEveryPointerExtentAndOrder) {
  using callx_detail::CompletedArrayPrefix;
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  Prefix.SavedAllocations = {{11, 0, 184}, {41, 0, 160}, {42, 0, 160}};
  Prefix.AllocationOrders = {{41, 0, 11, 0}, {42, 0, 11, 0}};
  ProvenValueSet Pointers(
      RegisterValue{RegisterValue::Kind::SymbolicAddress, 41, 0});
  Pointers.join(RegisterValue{RegisterValue::Kind::SymbolicAddress, 42, 0});
  EXPECT_EQ(Prefix.savedBoundAboveWrite(Pointers, 64), 11u);
  Prefix.AllocationOrders.pop_back();
  EXPECT_FALSE(Prefix.savedBoundAboveWrite(Pointers, 64));
  Prefix.AllocationOrders.push_back({42, 0, 11, 0});
  Pointers.join(RegisterValue{RegisterValue::Kind::SymbolicAddress, 42, 97});
  EXPECT_FALSE(Prefix.savedBoundAboveWrite(Pointers, 64));
}

TEST(SBFCallXContexts, BoundedCallerStackWriteStaysOutsideCheckedHeap) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue Stack{RegisterValue::Kind::StackAddress,
                            kStackStart + 4096, -168};
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{{11}, 0, 624};
  StoredRegisterMemory Facts;
  Facts.setFrameTranslationLimit(516096);
  EXPECT_TRUE(Prefix.writeWithinBoundedStack(Stack, 0, 8, Facts));
  EXPECT_TRUE(Prefix.writeInsideAllocation(
      RegisterValue{RegisterValue::Kind::SymbolicAddress, 11}, 0, 8));
  EXPECT_FALSE(
      Prefix.writeWithinBoundedStack(Stack, 0, 8, StoredRegisterMemory{}));
  const RegisterValue CrossesRegion{RegisterValue::Kind::StackAddress,
                                    kHeapStart - 4, 0};
  EXPECT_FALSE(Prefix.writeWithinBoundedStack(CrossesRegion, 0, 8, Facts));
  const RegisterValue BeforeRegion{RegisterValue::Kind::StackAddress,
                                   kStackStart + 4096, -5000};
  EXPECT_FALSE(Prefix.writeWithinBoundedStack(BeforeRegion, 0, 8, Facts));
  ProvenValueSet Mixed(Stack);
  Mixed.join(RegisterValue{RegisterValue::Kind::SymbolicAddress, 12, 0});
  EXPECT_FALSE(Prefix.writeWithinBoundedStack(Mixed, 0, 8, Facts));
}

TEST(SBFCallXContexts, BoundedAllocationRoleNeedsEveryReturningExtent) {
  using namespace callx_detail;
  CompletedArrayPrefix First;
  First.HeapBelowArray = true;
  First.Allocation = CompletedArrayPrefix::AllocationBelowArray{{41}, 0, 160};
  CompletedArrayPrefix Short;
  Short.HeapBelowArray = true;
  Short.Allocation = CompletedArrayPrefix::AllocationBelowArray{{42}, 0, 56};
  ProvenValueSet Both(RegisterValue{RegisterValue::Kind::SymbolicAddress, 41});
  Both.join(RegisterValue{RegisterValue::Kind::SymbolicAddress, 42});
  const std::vector<uint64_t> FirstDefined{41};
  const std::vector<uint64_t> SecondDefined{42};
  auto Mixed = First;
  Mixed.meet(Short, FirstDefined, SecondDefined);
  EXPECT_TRUE(Mixed.writeInsideAllocation(Both, 0, 56));
  EXPECT_FALSE(Mixed.writeInsideAllocation(Both, 0, 64));

  Short.Allocation->MinimumBytes = 160;
  auto Wide = First;
  Wide.meet(Short, FirstDefined, SecondDefined);
  ASSERT_TRUE(Wide.writeInsideAllocation(Both, 0, 64));
  EXPECT_FALSE(Wide.writeInsideAllocation(Both, 97, 64));
  Wide.BoundedAllocationRegisters = registerBit(7) | registerBit(8);
  auto Returned = Wide;
  Returned.forgetRegisters(registerBit(7) | registerBit(8));
  Returned.clearAllocations();
  Returned.restoreUnchangedSavedRegisters(Wide, registerBit(7));
  EXPECT_EQ(Returned.BoundedAllocationRegisters, registerBit(7));
}

TEST(SBFCallXContexts, TaggedBorrowMeetKeepsOnlyCommonExtent) {
  using namespace callx_detail;
  const RegisterValue Payload{RegisterValue::Kind::StackAddress,
                              kStackStart + 256};
  StoredRegisterMemory First;
  First.writeValues(Payload,
                    RegisterValue{RegisterValue::Kind::Constant, 8, 41});
  StoredRegisterMemory Second;
  Second.writeValues(Payload,
                     RegisterValue{RegisterValue::Kind::Constant, 8, 42});
  auto Shared = First;
  meetBoundedAllocationMarkers(Shared, Second);
  EXPECT_EQ(Shared.readValues(Payload).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 0}));

  auto Same = First;
  meetBoundedAllocationMarkers(Same, First);
  EXPECT_EQ(Same.readValues(Payload).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 41}));

  StoredRegisterMemory Unproved;
  auto Missing = First;
  meetBoundedAllocationMarkers(Missing, Unproved);
  EXPECT_TRUE(Missing.readValues(Payload).unknown());
}

TEST(SBFCallXContexts, CompletedArrayMeetKeepsCommonBoundedExtent) {
  using namespace callx_detail;
  const RegisterValue Payload{RegisterValue::Kind::StackAddress,
                              kStackStart + 256};
  CompletedArrayPrefix First, Second;
  First.HeapBelowArray = Second.HeapBelowArray = true;
  First.Cells.writeValues(Payload,
                          RegisterValue{RegisterValue::Kind::Constant, 8, 41});
  Second.Cells.writeValues(Payload,
                           RegisterValue{RegisterValue::Kind::Constant, 8, 42});
  auto Shared = First;
  Shared.meet(Second, {}, {});
  EXPECT_EQ(Shared.Cells.readValues(Payload).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 0}));

  CompletedArrayPrefix Unproved;
  Unproved.HeapBelowArray = true;
  Shared = First;
  Shared.meet(Unproved, {}, {});
  EXPECT_TRUE(Shared.Cells.readValues(Payload).unknown());
}

TEST(SBFCallXContexts, CompletedArrayBooleanFieldsRequireEveryPath) {
  using callx_detail::CompletedArrayPrefix;
  CompletedArrayPrefix Original;
  Original.BooleanFields = 0b111;
  CompletedArrayPrefix Duplicate;
  Duplicate.BooleanFields = 0b011;
  Original.meet(Duplicate, {}, {});
  EXPECT_EQ(Original.BooleanFields, 0b011);

  CompletedArrayPrefix Unchecked;
  Original.meet(Unchecked, {}, {});
  EXPECT_EQ(Original.BooleanFields, 0);
}

TEST(SBFCallXContexts, CountedAllocationExtentRequiresEveryJoinedPath) {
  using namespace callx_detail;
  const RegisterValue SecondRecord{RegisterValue::Kind::SymbolicAddress, 41,
                                   34};
  CompletedArrayPrefix Long, Short;
  Long.HeapBelowArray = Short.HeapBelowArray = true;
  Long.Allocation = CompletedArrayPrefix::AllocationBelowArray{
      {41}, 0, 68, 34, registerBit(7)};
  Short.Allocation = CompletedArrayPrefix::AllocationBelowArray{
      {41}, 0, 34, 34, registerBit(7)};
  ASSERT_TRUE(Long.writeInsideAllocation(SecondRecord, 24, 8));
  ASSERT_FALSE(Short.writeInsideAllocation(SecondRecord, 24, 8));

  Long.meet(Short, {41}, {41});
  ASSERT_TRUE(Long.Allocation);
  EXPECT_EQ(Long.Allocation->MinimumBytes, 34u);
  EXPECT_FALSE(Long.writeInsideAllocation(SecondRecord, 24, 8));
  EXPECT_EQ(Long.Allocation->RequestCarriers, registerBit(7));

  Short.Allocation->RequestStride = 8;
  Long.meet(Short, {41}, {41});
  ASSERT_TRUE(Long.Allocation);
  EXPECT_EQ(Long.Allocation->RequestCarriers, 0u);
  Long.Allocation->RequestCarriers = registerBit(7);
  Long.forgetRegisters(registerBit(7));
  EXPECT_EQ(Long.Allocation->RequestCarriers, 0u);
}

TEST(SBFCallXContexts, RecordHeadWitnessRequiresSamePointerAndLiveHead) {
  using namespace callx_detail;
  const RegisterValue PointerCell{RegisterValue::Kind::StackAddress,
                                  kStackStart + 256};
  const RegisterValue CopyCell{RegisterValue::Kind::StackAddress,
                               kStackStart + 512};
  const RegisterValue Head{RegisterValue::Kind::SymbolicAddress, 41};
  const RegisterValue OtherHead{RegisterValue::Kind::SymbolicAddress, 42};
  const RegisterValue Record{RegisterValue::Kind::Constant, 11, 1};
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  auto Addresses = std::make_shared<SymbolicAddressSpace>(43);
  (*Addresses)[41] = {kHeapStart + 1024, kHeapStart + 1536};
  (*Addresses)[42] = {kHeapStart + 2048, kHeapStart + 2560};
  Prefix.Cells.setCoordinates(std::make_shared<StoredMemoryCoordinates>(
      StoredMemoryCoordinates{4096, Addresses}));
  Prefix.Cells.writeValues(Head, Record);
  Prefix.Cells.writeValues(PointerCell, Head);
  EXPECT_TRUE(isRecordHeadPointerWitness(
      Prefix.Cells.readValues(PointerCell).singleton()));
  EXPECT_EQ(Prefix.Cells.readValues(Head).singleton(), Record);

  auto Copied = Prefix;
  Copied.copyPointerMarkers(PointerCell, CopyCell, sizeof(uint64_t));
  EXPECT_EQ(Copied.Cells.readValues(CopyCell).singleton(), Head);

  auto Same = Prefix;
  Same.meet(Copied, {}, {});
  EXPECT_EQ(Same.Cells.readValues(PointerCell).singleton(), Head);

  auto Different = Prefix;
  Different.Cells.writeValues(PointerCell, OtherHead);
  Same = Prefix;
  Same.meet(Different, {}, {});
  EXPECT_EQ(Same.Cells.readValues(PointerCell).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 0}));

  auto Generic = Prefix;
  Generic.Cells.writeValues(PointerCell,
                            RegisterValue{RegisterValue::Kind::Constant, 8});
  Same = Prefix;
  Same.meet(Generic, {}, {});
  EXPECT_EQ(Same.Cells.readValues(PointerCell).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 0}));

  Prefix.Cells.invalidate(Head, sizeof(uint64_t));
  EXPECT_TRUE(Prefix.Cells.readValues(Head).unknown());
  EXPECT_FALSE(
      isInitializedRecordMarker(Prefix.Cells.readValues(Head).singleton()));
}

TEST(SBFCallXContexts, JoinedObjectPointersRequireEveryLiveRecordField) {
  using namespace callx_detail;
  const RegisterValue PointerCell{RegisterValue::Kind::StackAddress,
                                  kStackStart + 256};
  const RegisterValue CopyCell{RegisterValue::Kind::StackAddress,
                               kStackStart + 512};
  const RegisterValue First{RegisterValue::Kind::SymbolicAddress, 41};
  const RegisterValue Second{RegisterValue::Kind::SymbolicAddress, 42};
  const RegisterValue Record{RegisterValue::Kind::Constant, 11, 1};
  auto Addresses = std::make_shared<SymbolicAddressSpace>(43);
  (*Addresses)[41] = {kHeapStart + 1024, kHeapStart + 1536};
  (*Addresses)[42] = {kHeapStart + 2048, kHeapStart + 2560};
  auto Coordinates = std::make_shared<StoredMemoryCoordinates>(
      StoredMemoryCoordinates{4096, Addresses});
  CompletedArrayPrefix Left, Right;
  Left.HeapBelowArray = Right.HeapBelowArray = true;
  Left.Cells.setCoordinates(Coordinates);
  Right.Cells.setCoordinates(Coordinates);
  const auto FirstField = *memoryAddress(First, 176);
  const auto SecondField = *memoryAddress(Second, 176);
  Left.Cells.writeValues(FirstField, Record);
  Left.Cells.writeValues(PointerCell, FirstField);
  Right.Cells.writeValues(SecondField, Record);
  Right.Cells.writeValues(PointerCell, SecondField);
  Left.meet(Right, {41}, {42});
  const auto Witnesses = Left.Cells.readValues(PointerCell);
  ASSERT_TRUE(isRecordFieldPointerWitnessSet(Witnesses));
  EXPECT_EQ(Witnesses.values().size(), 2u);
  EXPECT_EQ(commonCompletedCellMarker(Witnesses, 0, Left.Cells), Record);
  ProvenValueSet Objects(First);
  Objects.join(Second);
  EXPECT_EQ(Left.recordObjectBasesAt(PointerCell), Objects);
  EXPECT_EQ(Left.recordObjectField(First), FirstField);

  Left.copyPointerMarkers(PointerCell, CopyCell, sizeof(uint64_t));
  EXPECT_EQ(Left.Cells.readValues(CopyCell), Witnesses);
  Left.Cells.invalidate(SecondField, sizeof(uint64_t));
  EXPECT_FALSE(Left.recordObjectBasesAt(CopyCell));
  EXPECT_FALSE(Left.recordObjectField(Second));
  EXPECT_EQ(commonCompletedCellMarker(Witnesses, 0, Left.Cells),
            RegisterValue{});
}

TEST(SBFCallXContexts, MarkedOlderRecordWordSurvivesLaterCheckedBump) {
  using namespace callx_detail;
  const RegisterValue Head{RegisterValue::Kind::SymbolicAddress, 41};
  const RegisterValue NewBump{RegisterValue::Kind::SymbolicAddress, 42};
  const RegisterValue Record{RegisterValue::Kind::Constant, 11, 1};
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  auto Addresses = std::make_shared<SymbolicAddressSpace>(43);
  (*Addresses)[41] = {kHeapStart + 8, kHeapStart + 2048};
  (*Addresses)[42] = {kHeapStart + 8, kHeapStart + 2048};
  Prefix.Cells.setCoordinates(std::make_shared<StoredMemoryCoordinates>(
      StoredMemoryCoordinates{4096, Addresses}));
  Prefix.Cells.writeValues(Head, Record);
  Prefix.rememberMarkedRecordCells();
  Prefix.rememberMarkedRecordCells();
  ASSERT_EQ(Prefix.SavedAllocations.size(), 1u);
  EXPECT_EQ(Prefix.SavedAllocations.front(),
            (CompletedArrayPrefix::SavedAllocation{41, 0, 8}));
  const auto Earlier = Prefix.pointerBearingAllocations(Prefix.Cells);
  EXPECT_EQ(Earlier, (std::vector<std::pair<uint64_t, int64_t>>{{41, 0}}));

  Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{{42}, 0, 136};
  Prefix.rememberAllocationOrder(42, 0, Earlier);
  EXPECT_TRUE(Prefix.savedCellAboveCurrentAllocation(Head, sizeof(uint64_t)));
  Prefix.Cells.invalidate(
      NewBump, sizeof(uint64_t),
      [&](const StoredRegisterMemory &, const RegisterValue &Cell,
          unsigned Width) {
        return Prefix.writeInsideCurrentAllocation(ProvenValueSet(NewBump), 0,
                                                   sizeof(uint64_t)) &&
               Prefix.savedCellAboveCurrentAllocation(Cell, Width);
      });
  EXPECT_EQ(Prefix.Cells.readValues(Head).singleton(), Record);

  auto Unmarked = Prefix;
  Unmarked.SavedAllocations.clear();
  Unmarked.Allocation.reset();
  Unmarked.AllocationOrders.clear();
  Unmarked.Cells.writeValues(
      Head, RegisterValue{RegisterValue::Kind::Constant, 11, 0});
  Unmarked.rememberMarkedRecordCells();
  EXPECT_TRUE(Unmarked.SavedAllocations.empty());
}

TEST(SBFCallXContexts, CompletedArrayMeetRetainsProvedRecordBound) {
  using namespace callx_detail;
  const RegisterValue Payload{RegisterValue::Kind::StackAddress,
                              kStackStart + 256};
  const RegisterValue Record{RegisterValue::Kind::SymbolicAddress, 11, 176};
  CompletedArrayPrefix Left, Right;
  Left.HeapBelowArray = Right.HeapBelowArray = true;
  Left.SavedAllocations = {{11, 0, 184}, {41, 0, 160}};
  Right.SavedAllocations = {{11, 0, 184}, {42, 0, 160}};
  Left.AllocationOrders = {{41, 0, 11, 0}};
  Right.AllocationOrders = {{42, 0, 11, 0}};
  auto Addresses = std::make_shared<SymbolicAddressSpace>(12);
  (*Addresses)[11] = {kHeapStart + 1024, kHeapStart + 2048};
  auto Coordinates = std::make_shared<StoredMemoryCoordinates>(
      StoredMemoryCoordinates{4096, Addresses});
  Left.Cells.setCoordinates(Coordinates);
  Right.Cells.setCoordinates(Coordinates);
  Left.Cells.writeValues(Record,
                         RegisterValue{RegisterValue::Kind::Constant, 11, 0});
  Right.Cells.writeValues(Record,
                          RegisterValue{RegisterValue::Kind::Constant, 11, 0});
  Left.Cells.writeValues(Payload,
                         RegisterValue{RegisterValue::Kind::Constant, 8, 41});
  Right.Cells.writeValues(Payload,
                          RegisterValue{RegisterValue::Kind::Constant, 8, 42});
  EXPECT_EQ(Left.Cells.readValues(Record).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11, 0}));
  EXPECT_EQ(Right.Cells.readValues(Record).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11, 0}));
  EXPECT_TRUE(Left.cellInSavedAllocation(11, Record, 8));
  EXPECT_TRUE(Right.cellInSavedAllocation(11, Record, 8));
  EXPECT_TRUE(Left.savedAllocationBelow(41, 11));
  EXPECT_TRUE(Right.savedAllocationBelow(42, 11));
  auto Joined = Left;
  Joined.meet(Right, {}, {});
  EXPECT_EQ(Joined.Cells.readValues(Payload).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 11}));
  EXPECT_TRUE(Joined.writeBelowSavedAllocationCell(11, Record, 8));

  Right.AllocationOrders.clear();
  Joined = Left;
  Joined.meet(Right, {}, {});
  EXPECT_EQ(Joined.Cells.readValues(Payload).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 0}));
}

TEST(SBFCallXContexts, ExactStackCopyTransfersOnlyCompleteBorrowWords) {
  using namespace callx_detail;
  const RegisterValue Source{RegisterValue::Kind::StackAddress,
                             kStackStart + 257};
  const RegisterValue Destination{RegisterValue::Kind::StackAddress,
                                  kStackStart + 513};
  const auto From = *memoryAddress(Source, 55);
  const auto To = *memoryAddress(Destination, 55);
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  Prefix.Cells.writeValues(From,
                           RegisterValue{RegisterValue::Kind::Constant, 8, 41});
  Prefix.Cells.writeValues(*memoryAddress(Destination, 80),
                           RegisterValue{RegisterValue::Kind::Constant, 8, 42});
  Prefix.Cells.writeValues(*memoryAddress(Destination, 128),
                           RegisterValue{RegisterValue::Kind::Constant, 8, 43});

  auto Full = Prefix;
  Full.copyPointerMarkers(Source, Destination, 127);
  EXPECT_EQ(Full.Cells.readValues(To).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 41}));
  EXPECT_TRUE(Full.Cells.readValues(*memoryAddress(Destination, 80)).unknown());
  EXPECT_EQ(Full.Cells.readValues(*memoryAddress(Destination, 128)).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 43}));

  auto Partial = Prefix;
  Partial.copyPointerMarkers(Source, Destination, 62);
  EXPECT_TRUE(Partial.Cells.readValues(To).unknown());
  EXPECT_EQ(Partial.Cells.readValues(From).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 8, 41}));
}

TEST(SBFCallXContexts,
     UnalignedCopyPreservesCheckedBoxPointersOnlyWhenComplete) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue Source{RegisterValue::Kind::StackAddress,
                             kStackStart + 257};
  const RegisterValue Destination{RegisterValue::Kind::StackAddress,
                                  kStackStart + 513};
  CompletedArrayPrefix Prefix;
  for (const auto [Offset, Marker] :
       {std::pair{15, 9}, std::pair{23, 10}, std::pair{31, 7}})
    Prefix.Cells.writeValues(*memoryAddress(Source, Offset),
                             RegisterValue{RegisterValue::Kind::Constant,
                                           static_cast<uint64_t>(Marker)});

  auto Full = Prefix;
  Full.copyPointerMarkers(Source, Destination, 127);
  for (const auto [Offset, Marker] :
       {std::pair{15, 9}, std::pair{23, 10}, std::pair{31, 7}})
    EXPECT_EQ(
        Full.Cells.readValues(*memoryAddress(Destination, Offset)).singleton(),
        (RegisterValue{RegisterValue::Kind::Constant,
                       static_cast<uint64_t>(Marker)}));

  auto Partial = Prefix;
  Partial.copyPointerMarkers(Source, Destination, 22);
  EXPECT_TRUE(
      Partial.Cells.readValues(*memoryAddress(Destination, 15)).unknown());
  EXPECT_EQ(Partial.Cells.readValues(*memoryAddress(Source, 15)).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 9}));
}

TEST(SBFCallXContexts, InitializedRecordMarkerSurvivesCheckedObjectCopy) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue Source{RegisterValue::Kind::StackAddress,
                             kStackStart + 512};
  const RegisterValue Destination{RegisterValue::Kind::SymbolicAddress, 41};
  const auto SourceField = *memoryAddress(Source, 176);
  const auto DestinationField = *memoryAddress(Destination, 176);
  CompletedArrayPrefix Prefix;
  Prefix.Cells.writeValues(SourceField,
                           RegisterValue{RegisterValue::Kind::Constant, 11});
  Prefix.Cells.writeValues(*memoryAddress(Source, 168),
                           RegisterValue{RegisterValue::Kind::Constant, 8, 42});

  auto Complete = Prefix;
  Complete.copyPointerMarkers(Source, Destination, 184);
  EXPECT_EQ(Complete.Cells.readValues(DestinationField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));
  EXPECT_TRUE(
      Complete.Cells.readValues(*memoryAddress(Destination, 168)).unknown());

  auto Partial = Prefix;
  Partial.copyPointerMarkers(Source, Destination, 183);
  EXPECT_TRUE(Partial.Cells.readValues(DestinationField).unknown());

  Complete.Cells.meet(Partial.Cells);
  EXPECT_TRUE(Complete.Cells.readValues(DestinationField).unknown());

  auto Certified = Prefix;
  Certified.HeapBelowArray = true;
  Certified.Allocation =
      CompletedArrayPrefix::AllocationBelowArray{{41}, 0, 184};
  Certified.copyPointerMarkers(Source, Destination, 184);
  EXPECT_EQ(Certified.Cells.readValues(DestinationField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11, 1}));
  Certified.Allocation.reset();
  Certified.invalidateCheckedBoxWrite(Certified.Cells, sizeof(uint64_t),
                                      kHeapStart + 2048);
  EXPECT_EQ(Certified.Cells.readValues(DestinationField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11, 1}));

  auto UnknownAllocation = Prefix;
  UnknownAllocation.copyPointerMarkers(Source, Destination, 184);
  UnknownAllocation.invalidateCheckedBoxWrite(
      UnknownAllocation.Cells, sizeof(uint64_t), kHeapStart + 2048);
  EXPECT_TRUE(UnknownAllocation.Cells.readValues(DestinationField).unknown());
}

TEST(SBFCallXContexts, MergedSavedBoxLoadRequiresEveryMarkedCell) {
  using namespace callx_detail;
  StoredRegisterMemory Cells;
  const RegisterValue First{RegisterValue::Kind::StackAddress,
                            kStackStart + 8192};
  ProvenValueSet Sources(First);
  const RegisterValue Marker{RegisterValue::Kind::Constant, 9, 0};
  Cells.writeValues(First, Marker);
  for (uint64_t Offset : {48u, 96u}) {
    const RegisterValue Cell{RegisterValue::Kind::StackAddress,
                             kStackStart + 8192 + Offset};
    Sources.join(Cell);
    Cells.writeValues(Cell, Marker);
  }
  EXPECT_EQ(commonCompletedCellMarker(Sources, 0, Cells), Marker);

  const RegisterValue Last{RegisterValue::Kind::StackAddress,
                           kStackStart + 8192 + 96};
  Cells.invalidate(Last, sizeof(uint64_t));
  EXPECT_EQ(commonCompletedCellMarker(Sources, 0, Cells), RegisterValue{});
  Cells.writeValues(Last, RegisterValue{RegisterValue::Kind::Constant, 10, 0});
  EXPECT_EQ(commonCompletedCellMarker(Sources, 0, Cells), RegisterValue{});
}

TEST(SBFCallXContexts, CheckedFirstBoxTailHasOnlySixteenBytes) {
  using namespace callx_detail;
  CompletedArrayPrefix Prefix;
  Prefix.FirstBoxRegisters = registerBit(1);
  Prefix.FirstBoxTailRegisters = registerBit(2);
  EXPECT_TRUE(Prefix.writeInsideCheckedFirstBox(1, 24, 8));
  EXPECT_FALSE(Prefix.writeInsideCheckedFirstBox(1, 25, 8));
  EXPECT_TRUE(Prefix.writeInsideCheckedFirstBox(2, 0, 8));
  EXPECT_TRUE(Prefix.writeInsideCheckedFirstBox(2, 8, 8));
  EXPECT_FALSE(Prefix.writeInsideCheckedFirstBox(2, 9, 8));
  EXPECT_FALSE(Prefix.writeInsideCheckedFirstBox(2, -1, 8));
  EXPECT_FALSE(Prefix.writeInsideCheckedFirstBox(3, 0, 8));
  Prefix.forgetRegisters(registerBit(2));
  EXPECT_FALSE(Prefix.writeInsideCheckedFirstBox(2, 0, 8));
}

TEST(SBFCallXContexts, CheckedBoxWriteRetainsOnlyLaterRecordCells) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue Later{RegisterValue::Kind::SymbolicAddress, 41};
  const RegisterValue Earlier{RegisterValue::Kind::SymbolicAddress, 43};
  const RegisterValue Uncertified{RegisterValue::Kind::SymbolicAddress, 42};
  const auto LaterField = *memoryAddress(Later, 176);
  const auto EarlierField = *memoryAddress(Earlier, 176);
  const auto UncertifiedField = *memoryAddress(Uncertified, 176);
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{{41}, 0, 184};
  Prefix.SavedAllocations.push_back({43, 0, 184});
  Prefix.Cells.refineCapturedRange(Later, {kHeapStart + 512, kHeapStart + 512});
  Prefix.Cells.writeValues(EarlierField,
                           RegisterValue{RegisterValue::Kind::Constant, 11});
  Prefix.Cells.writeValues(
      LaterField, RegisterValue{RegisterValue::Kind::Constant, 11},
      sizeof(uint64_t),
      [&](const StoredRegisterMemory &, const RegisterValue &Cell,
          unsigned Width) {
        return Prefix.savedCellAboveCurrentAllocation(Cell, Width);
      });

  auto Checked = Prefix;
  ASSERT_EQ(Checked.Cells.readValues(LaterField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));
  Checked.invalidateCheckedBoxWrite(Checked.Cells, sizeof(uint64_t),
                                    kHeapStart + 2048);
  EXPECT_EQ(Checked.Cells.readValues(LaterField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));
  EXPECT_EQ(Checked.Cells.readValues(EarlierField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));

  auto UncertifiedCase = Prefix;
  UncertifiedCase.Cells.clear();
  UncertifiedCase.Cells.refineCapturedRange(
      Uncertified, {kHeapStart + 1024, kHeapStart + 1024});
  UncertifiedCase.Cells.writeValues(
      UncertifiedField, RegisterValue{RegisterValue::Kind::Constant, 11});
  UncertifiedCase.invalidateCheckedBoxWrite(
      UncertifiedCase.Cells, sizeof(uint64_t), kHeapStart + 2048);
  EXPECT_TRUE(UncertifiedCase.Cells.readValues(UncertifiedField).unknown());

  auto Unchecked = Prefix;
  Unchecked.HeapBelowArray = false;
  Unchecked.invalidateCheckedBoxWrite(Unchecked.Cells, sizeof(uint64_t),
                                      kHeapStart + 2048);
  EXPECT_TRUE(Unchecked.Cells.readValues(LaterField).unknown());
}

TEST(SBFCallXContexts, CheckedCopyPreservesOlderRecordAllocation) {
  using callx_detail::CompletedArrayPrefix;
  const RegisterValue Source{RegisterValue::Kind::StackAddress,
                             kStackStart + 512};
  const RegisterValue Older{RegisterValue::Kind::SymbolicAddress, 41};
  const RegisterValue Newer{RegisterValue::Kind::SymbolicAddress, 42};
  const auto SourceField = *memoryAddress(Source, 176);
  const auto OlderField = *memoryAddress(Older, 176);
  const auto NewerField = *memoryAddress(Newer, 176);
  CompletedArrayPrefix Prefix;
  Prefix.HeapBelowArray = true;
  Prefix.SavedAllocations.push_back({41, 0, 184});
  Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{{42}, 0, 184};
  Prefix.Cells.setFrameTranslationLimit(0);
  auto Addresses = std::make_shared<SymbolicAddressSpace>(43);
  (*Addresses)[41] = {kHeapStart + 8, kHeapStart + 4096};
  (*Addresses)[42] = {kHeapStart + 8, kHeapStart + 4096};
  Prefix.Cells.setSymbolicAddresses(Addresses);
  Prefix.Cells.writeValues(OlderField,
                           RegisterValue{RegisterValue::Kind::Constant, 11});
  ASSERT_EQ(Prefix.Cells.readValues(OlderField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));
  Prefix.Cells.writeValues(SourceField,
                           RegisterValue{RegisterValue::Kind::Constant, 11});
  ASSERT_EQ(Prefix.Cells.readValues(SourceField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));
  ASSERT_EQ(Prefix.Cells.readValues(OlderField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));

  auto Ordered = Prefix;
  ASSERT_EQ(Ordered.Cells.readValues(OlderField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));
  ASSERT_TRUE(
      Ordered.writeInsideCurrentAllocation(ProvenValueSet(Newer), 0, 184));
  ASSERT_TRUE(Ordered.savedCellAboveCurrentAllocation(OlderField, 8));
  auto Probe = Ordered.Cells;
  unsigned SeenOlder = 0;
  Probe.invalidate(
      Newer, 184,
      [&](const StoredRegisterMemory &Facts, const RegisterValue &Cell,
          unsigned Width) {
        if (Cell != OlderField)
          return false;
        ++SeenOlder;
        EXPECT_EQ(Width, 8u);
        EXPECT_EQ(Facts.readValues(Cell).singleton(),
                  (RegisterValue{RegisterValue::Kind::Constant, 11}));
        return Ordered.savedCellAboveCurrentAllocation(Cell, Width);
      });
  EXPECT_GT(SeenOlder, 0u);
  EXPECT_EQ(Probe.readValues(OlderField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));
  Ordered.copyPointerMarkers(Source, Newer, 184);
  EXPECT_EQ(Ordered.Cells.readValues(OlderField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11}));
  EXPECT_EQ(Ordered.Cells.readValues(NewerField).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 11, 1}));

  auto Uncertified = Prefix;
  Uncertified.HeapBelowArray = false;
  Uncertified.copyPointerMarkers(Source, Newer, 184);
  EXPECT_TRUE(Uncertified.Cells.readValues(OlderField).unknown());
}

TEST(SBFCallXContexts, WidenedHeapStoreKeepsDisjointStackMarkers) {
  const RegisterValue Stack{RegisterValue::Kind::StackAddress,
                            kStackStart + 256};
  const RegisterValue Overlap{RegisterValue::Kind::Constant, kHeapStart + 64};
  const RegisterValue Disjoint{RegisterValue::Kind::Constant, kHeapStart + 256};
  StoredRegisterMemory Cells;
  Cells.setCoordinates(std::make_shared<StoredMemoryCoordinates>(
      StoredMemoryCoordinates{4096, nullptr}));
  Cells.writeValues(Stack, RegisterValue{RegisterValue::Kind::Constant, 1});
  Cells.writeValues(Overlap, RegisterValue{RegisterValue::Kind::Constant, 8});
  Cells.writeValues(Disjoint, RegisterValue{RegisterValue::Kind::Constant, 7});
  const auto Base = unsignedRangeValue({kHeapStart + 32, kHeapStart + 96});
  Cells.invalidate(offsetMemoryAccess(Base, 32), 8);
  EXPECT_EQ(Cells.readValues(Stack).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 1}));
  EXPECT_TRUE(Cells.readValues(Overlap).unknown());
  EXPECT_EQ(Cells.readValues(Disjoint).singleton(),
            (RegisterValue{RegisterValue::Kind::Constant, 7}));
  Cells.invalidate(offsetMemoryAccess(RegisterValue{}, 0), 8);
  EXPECT_TRUE(Cells.empty());
}

TEST(SBFCallXContexts, GuardedForwardingKeepsLiteralOriginsAtFactBudget) {
  constexpr unsigned Word = sizeof(uint64_t);
  constexpr size_t Capacity = kMaxModeledScratchBytes / Word;
  StoredRegisterMemory Values, Origins, Selected;
  Values.setFrameTranslationLimit(0);
  const RegisterValue Status{RegisterValue::Kind::StackAddress,
                             kStackStart + 4096};
  const auto Payload = *memoryAddress(Status, Word);
  const RegisterValue One{RegisterValue::Kind::Constant, 1};
  for (size_t I = 0; I + 1 < Capacity; ++I)
    Values.writeValues(kHeapStart + I * Word, One);
  Values.writeValues(*memoryAddress(Payload, Word), One);
  ASSERT_EQ(Values.size(), Capacity);

  ProvenValueSet Forwarded(RegisterValue{RegisterValue::Kind::Constant, 0});
  Forwarded.join(One);
  Selected.writeValues(Status, Forwarded);
  Selected.writeValues(Payload,
                       unsignedRangeValue({kHeapStart, kHeapStart + 512}));
  callx_detail::restoreTaggedValues(Selected, {{Status, Word}, {Payload, Word}},
                                    Values, Origins, std::pair{Status, Word});
  EXPECT_EQ(Values.size(), Capacity);
  EXPECT_EQ(Values.readValues(kHeapStart), ProvenValueSet(One));
  EXPECT_TRUE(Values.readValues(Status).unknown());
  EXPECT_EQ(Origins.readValues(Status),
            ProvenValueSet(unsignedRangeValue({0, 1})));
  EXPECT_FALSE(Values.readValues(Payload).unknown());
  EXPECT_TRUE(Origins.readValues(Payload).unknown());

  StoredRegisterMemory Unobserved;
  callx_detail::restoreTaggedValues(Selected, {{Status, Word}, {Payload, Word}},
                                    Values, Unobserved, std::nullopt);
  EXPECT_TRUE(Unobserved.readValues(Status).unknown());

  auto Joined = Origins;
  Joined.meet(StoredRegisterMemory{});
  EXPECT_TRUE(Joined.readValues(Status).unknown());
  Origins.invalidate(*memoryAddress(Status, Word - 1), 1);
  EXPECT_TRUE(Origins.readValues(Status).unknown());

  ProvenValueSet Sparse(RegisterValue{RegisterValue::Kind::Constant, 0});
  Sparse.join(RegisterValue{RegisterValue::Kind::Constant, 2});
  Selected.writeValues(Status, Sparse);
  callx_detail::restoreTaggedValues(Selected, {{Status, Word}, {Payload, Word}},
                                    Values, Origins, std::pair{Status, Word});
  EXPECT_EQ(Origins.readValues(Status), Sparse);
}

TEST(SBFCallXContexts, CertifiedWritePreservesDisjointCellAtFactBudget) {
  StoredRegisterMemory Cells;
  const RegisterValue Saved{RegisterValue::Kind::StackAddress,
                            kStackStart + 256};
  const RegisterValue Marker{RegisterValue::Kind::Constant, 42};
  Cells.writeValues(Saved, Marker);
  Cells.preferCells({Saved});
  constexpr size_t Capacity = kMaxModeledScratchBytes / sizeof(uint64_t);
  for (size_t I = 0; I < Capacity - 1; ++I)
    Cells.writeValues({RegisterValue::Kind::StackAddress,
                       Saved.Value + (I + 1) * sizeof(uint64_t)},
                      RegisterValue{RegisterValue::Kind::Constant, I});
  const RegisterValue New{RegisterValue::Kind::StackAddress,
                          Saved.Value + 8192};
  Cells.writeValues(New, Marker, sizeof(uint64_t),
                    [&](const StoredRegisterMemory &, const RegisterValue &Cell,
                        unsigned) { return Cell == Saved; });
  EXPECT_EQ(Cells.readValues(Saved).singleton(), Marker);
  EXPECT_EQ(Cells.readValues(New).singleton(), Marker);
}

TEST(SBFCallXContexts, CompletedArrayFootprintPreservesOnlyDisjointWrites) {
  StoredRegisterMemory Facts;
  constexpr uint64_t Array = kHeapStart + 4096;
  ProvenValueSet Bases(RegisterValue{RegisterValue::Kind::Constant, Array, 0});
  const ProvenValueSet Count(
      RegisterValue{RegisterValue::Kind::Constant, 3, 0});
  const auto MayWrite = [&](RegisterValue Destination, int64_t Offset,
                            uint64_t Size) {
    return callx_detail::mayWriteCompletedAccountArray(
        ProvenValueSet(Destination), Offset, Size, Bases, Count, Facts);
  };
  EXPECT_FALSE(MayWrite({RegisterValue::Kind::Constant, Array - 8, 0}, 0, 8));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::Constant, Array - 8, 0}, 0, 9));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::Constant, Array + 143, 0}, 0, 1));
  EXPECT_FALSE(MayWrite({RegisterValue::Kind::Constant, Array + 144, 0}, 0, 1));
  EXPECT_TRUE(MayWrite({}, 0, 8));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::Constant, UINT64_MAX, 0}, 1, 8));

  Bases.join(RegisterValue{RegisterValue::Kind::Constant, kInputStart + 8, 0});
  EXPECT_TRUE(
      MayWrite({RegisterValue::Kind::Constant, kInputStart + 8, 0}, 0, 8));
  EXPECT_FALSE(MayWrite({RegisterValue::Kind::Constant, Array - 8, 0}, 0, 8));
  EXPECT_TRUE(callx_detail::mayWriteCompletedAccountArray(
      ProvenValueSet(RegisterValue{RegisterValue::Kind::Constant, Array, 0}), 0,
      8, Bases, ProvenValueSet{}, Facts));
  EXPECT_FALSE(callx_detail::mayWriteCompletedAccountArray(
      ProvenValueSet{}, 0, 8, Bases,
      ProvenValueSet(RegisterValue{RegisterValue::Kind::Constant, 0, 0}),
      Facts));
}

TEST(SBFCallXContexts, HeapCursorWriteUsesBoundAutomaticFrameCoordinates) {
  using namespace callx_detail;
  StoredRegisterMemory Facts;
  const auto MayWrite = [&](RegisterValue Value, int Offset) {
    return mayWriteWindow(ProvenValueSet(Value), Offset, 8, Facts, kHeapStart,
                          kHeapStart + sizeof(uint64_t));
  };
  const RegisterValue Caller{RegisterValue::Kind::StackAddress,
                             kStackStart + 4096, 0};
  EXPECT_TRUE(MayWrite(Caller, 621));
  Facts.setFrameTranslationLimit(4096);
  EXPECT_FALSE(MayWrite(Caller, 621));
  EXPECT_FALSE(MayWrite(
      {RegisterValue::Kind::StackAddress, kStackStart - 8192, 0}, 621));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::StackAddress, kStackStart,
                        static_cast<int64_t>(kMemoryRegionSize - 4095)},
                       0));
  EXPECT_TRUE(MayWrite({RegisterValue::Kind::StackAddress, 1, 0}, 0));
}

TEST(SBFCallXContexts, ArraySizeComesFromFullWidthValidatedCount) {
  using namespace callx_detail;
  MedInstruction I;
  I.Op = Operation::Mul;
  I.Form = OperandForm::DstImm;
  I.Dst = 8;
  I.Width = kDoubleWordBitWidth;
  I.Immediate = 48;
  I.Semantics.Immediate = ImmediateExtension::Full64;
  I.Semantics.WritesDestination = true;
  EXPECT_EQ(updatedArraySizeCarriers(0, registerBit(6), I), 0);
  const auto Size = updatedArraySizeCarriers(0, registerBit(8), I);
  ASSERT_EQ(Size, registerBit(8));
  I.Immediate = 40;
  EXPECT_EQ(updatedArraySizeCarriers(Size, registerBit(8), I), 0);
  I.Immediate = 48;
  I.Width = kWordBitWidth;
  EXPECT_EQ(updatedArraySizeCarriers(Size, registerBit(8), I), 0);
  I.Op = Operation::Mov;
  I.Form = OperandForm::DstSrc;
  I.Src = 8;
  I.Dst = 1;
  EXPECT_EQ(updatedArraySizeCarriers(Size, 0, I), Size);
  I.Width = kDoubleWordBitWidth;
  EXPECT_EQ(updatedArraySizeCarriers(Size, 0, I), Size | registerBit(1));
  I.Call = CallKind::Internal;
  EXPECT_EQ(updatedArraySizeCarriers(Size, 0, I), 0);
}

TEST(SBFCallXContexts, CheckedBoxFieldsUseWholeByteExtents) {
  using namespace callx_detail;
  EXPECT_EQ(touchedBoxFields(0, 8), 0);
  EXPECT_EQ(touchedBoxFields(8, 8), 0);
  EXPECT_EQ(touchedBoxFields(15, 2), BorrowZero);
  EXPECT_EQ(touchedBoxFields(16, 8), BorrowZero);
  EXPECT_EQ(touchedBoxFields(23, 2), BorrowZero | DataInInput);
  EXPECT_EQ(touchedBoxFields(24, 8), DataInInput);
  EXPECT_EQ(touchedBoxFields(31, 2), DataInInput | LengthBounded);
  EXPECT_EQ(touchedBoxFields(39, 1), LengthBounded);
  EXPECT_EQ(touchedBoxFields(16, 24), AllBoxFields);
}

TEST(SBFCallXContexts, CheckedRecordIteratorNeedsBothStoresAndFreshGuard) {
  using namespace callx_detail;
  const RegisterValue Source{RegisterValue::Kind::StackAddress,
                             kStackStart + 128};
  const RegisterValue Cursor{RegisterValue::Kind::StackAddress,
                             kStackStart + 256};
  const auto Remaining = *memoryAddress(Cursor, 8);
  CompletedArrayPrefix Initial;
  Initial.ArraySource = Source;
  Initial.Cells.writeValues(Remaining,
                            RegisterValue{RegisterValue::Kind::Constant, 4});
  Initial.trackIteratorCount(Remaining);
  ASSERT_FALSE(Initial.Iterator);
  Initial.Cells.writeValues(Cursor,
                            RegisterValue{RegisterValue::Kind::Constant, 3});
  Initial.trackIteratorCount(Remaining);
  ASSERT_TRUE(Initial.hasIteratorCells());

  MedInstruction Load;
  Load.Op = Operation::Load;
  Load.Width = kDoubleWordBitWidth;
  MedInstruction Add;
  Add.Op = Operation::Add;
  Add.Form = OperandForm::DstImm;
  Add.Width = kDoubleWordBitWidth;
  Add.Semantics.Immediate = ImmediateExtension::Full64;
  const auto Prepare = [&](CompletedArrayPrefix &Fact) {
    auto &I = *Fact.Iterator;
    Load.Dst = 1;
    I.transferRegister(Load, true, false);
    Load.Dst = 2;
    I.transferRegister(Load, false, true);
    I.selectNonempty();
    MedInstruction Save;
    Save.Op = Operation::Mov;
    Save.Form = OperandForm::DstSrc;
    Save.Width = kDoubleWordBitWidth;
    Save.Src = 1;
    Save.Dst = 6;
    I.transferRegister(Save, false, false);
    Add.Dst = 1;
    Add.Immediate = 48;
    I.transferRegister(Add, false, false);
    Add.Dst = 2;
    Add.Immediate = UINT64_MAX;
    I.transferRegister(Add, false, false);
  };
  const auto Store = [&](CompletedArrayPrefix &Fact,
                         const RegisterValue &Address, unsigned Src) {
    const auto Marker = Fact.iteratorStore(Address, registerBit(Src));
    Fact.Cells.invalidate(Address, 8);
    if (Marker)
      Fact.Cells.writeValues(Address, *Marker);
    Fact.pruneIterator();
    Fact.finishIteratorStore(Marker);
  };
  for (bool CursorFirst : {false, true}) {
    SCOPED_TRACE(CursorFirst);
    auto Fact = Initial;
    Prepare(Fact);
    const auto &First = CursorFirst ? Cursor : Remaining;
    const auto &Second = CursorFirst ? Remaining : Cursor;
    Store(Fact, First, CursorFirst ? 1 : 2);
    ASSERT_TRUE(Fact.hasIteratorCells());
    auto Interrupted = Fact;
    Interrupted.meet(Initial, {}, {});
    EXPECT_FALSE(Interrupted.Iterator);
    Store(Fact, Second, CursorFirst ? 2 : 1);
    ASSERT_TRUE(Fact.hasIteratorCells());
    EXPECT_FALSE(Fact.Iterator->Nonempty);
    EXPECT_FALSE(Fact.Iterator->AtStart);
    EXPECT_EQ(Fact.Iterator->CurrentRecordRegisters, registerBit(6));
    EXPECT_EQ(Fact.Iterator->PreviousRecordRegisters, registerBit(6));
    EXPECT_EQ(Fact.Iterator->CursorRegisters, registerBit(1));
    EXPECT_EQ(Fact.Iterator->RemainingRegisters, registerBit(2));
    auto Guarded = Fact;
    Guarded.selectIteratorNonempty(3);
    EXPECT_EQ(Guarded.NextRecordRegisters, 0);
    Guarded.selectIteratorNonempty(2);
    EXPECT_EQ(Guarded.NextRecordRegisters, registerBit(6));
    Guarded.Cells.invalidate(*memoryAddress(Remaining, 7), 1);
    Guarded.pruneIterator();
    EXPECT_FALSE(Guarded.Iterator);
    EXPECT_EQ(Guarded.NextRecordRegisters, registerBit(6));
    Guarded.forgetRegisters(registerBit(6));
    EXPECT_EQ(Guarded.NextRecordRegisters, 0);
    // A join of the initial and advanced states keeps a coherent pair. Its
    // next cursor needs another guard even though the old record remains valid.
    auto Joined = Fact;
    Joined.meet(Initial, {}, {});
    ASSERT_TRUE(Joined.hasIteratorCells());
    EXPECT_FALSE(Joined.Iterator->AtStart);
    EXPECT_EQ(Joined.Iterator->CurrentRecordRegisters, 0);
    Add.Dst = 1;
    Add.Immediate = 48;
    Fact.Iterator->transferRegister(Add, false, false);
    EXPECT_FALSE(Fact.iteratorStore(Cursor, registerBit(1)));
    Prepare(Fact);
    EXPECT_TRUE(Fact.iteratorStore(Cursor, registerBit(1)));
    // A write to even one byte of the descriptor breaks the relation.
    Fact.Cells.invalidate(*memoryAddress(Remaining, 7), 1);
    Fact.pruneIterator();
    EXPECT_FALSE(Fact.Iterator);
  }
  auto Wrong = Initial;
  Prepare(Wrong);
  EXPECT_FALSE(Wrong.iteratorStore(*memoryAddress(Cursor, 16), registerBit(1)));
  Store(Wrong, Cursor, 2);
  EXPECT_FALSE(Wrong.Iterator);
}

TEST(SBFCallXContexts, CheckedRecordIteratorSkipsOnlyAfterNextCountGuard) {
  using namespace callx_detail;
  const RegisterValue Source{RegisterValue::Kind::StackAddress,
                             kStackStart + 128};
  const RegisterValue Cursor{RegisterValue::Kind::StackAddress,
                             kStackStart + 256};
  const auto Remaining = *memoryAddress(Cursor, 8);
  CompletedArrayPrefix Initial;
  Initial.ArraySource = Source;
  Initial.Cells.writeValues(Cursor,
                            RegisterValue{RegisterValue::Kind::Constant, 3});
  Initial.Cells.writeValues(Remaining,
                            RegisterValue{RegisterValue::Kind::Constant, 4});
  Initial.trackIteratorCount(Remaining);
  ASSERT_TRUE(Initial.hasIteratorCells());

  MedInstruction Load;
  Load.Op = Operation::Load;
  Load.Width = kDoubleWordBitWidth;
  MedInstruction Save;
  Save.Op = Operation::Mov;
  Save.Form = OperandForm::DstSrc;
  Save.Width = kDoubleWordBitWidth;
  MedInstruction Add;
  Add.Op = Operation::Add;
  Add.Form = OperandForm::DstImm;
  Add.Width = kDoubleWordBitWidth;
  Add.Semantics.Immediate = ImmediateExtension::Full64;
  const auto Store = [&](CompletedArrayPrefix &Fact,
                         const RegisterValue &Address, unsigned Src) {
    const auto Marker = Fact.iteratorStore(Address, registerBit(Src));
    Fact.Cells.invalidate(Address, 8);
    if (Marker)
      Fact.Cells.writeValues(Address, *Marker);
    Fact.pruneIterator();
    Fact.finishIteratorStore(Marker);
  };

  for (bool CursorFirst : {false, true}) {
    SCOPED_TRACE(CursorFirst);
    auto Fact = Initial;
    auto &Iterator = *Fact.Iterator;
    Load.Dst = 1;
    Iterator.transferRegister(Load, true, false);
    Load.Dst = 2;
    Iterator.transferRegister(Load, false, true);
    Iterator.selectNonempty();
    Save.Src = 1;
    Save.Dst = 6;
    Iterator.transferRegister(Save, false, false);
    Save.Src = 2;
    Save.Dst = 7;
    Iterator.transferRegister(Save, false, false);
    Add.Dst = 1;
    Add.Immediate = 48;
    Iterator.transferRegister(Add, false, false);
    Add.Dst = 2;
    Add.Immediate = UINT64_MAX;
    Iterator.transferRegister(Add, false, false);
    Store(Fact, CursorFirst ? Cursor : Remaining, CursorFirst ? 1 : 2);
    Store(Fact, CursorFirst ? Remaining : Cursor, CursorFirst ? 2 : 1);
    ASSERT_TRUE(Fact.hasIteratorCells());
    EXPECT_EQ(Fact.Iterator->PreviousRecordRegisters, registerBit(6));
    EXPECT_EQ(Fact.Iterator->PreviousRemainingRegisters, registerBit(7));

    auto Unguarded = Fact;
    Add.Dst = 6;
    Add.Immediate = 96;
    Unguarded.Iterator->transferRegister(Add, false, false);
    Add.Dst = 7;
    Add.Immediate = UINT64_MAX - 1;
    Unguarded.Iterator->transferRegister(Add, false, false);
    EXPECT_FALSE(Unguarded.iteratorStore(Cursor, registerBit(6)));
    EXPECT_FALSE(Unguarded.iteratorStore(Remaining, registerBit(7)));

    Fact.selectIteratorNonempty(2);
    ASSERT_TRUE(Fact.Iterator->CanSkipNext);
    Add.Dst = 6;
    Add.Immediate = 96;
    Fact.Iterator->transferRegister(Add, false, false);
    Add.Dst = 7;
    Add.Immediate = UINT64_MAX - 1;
    Fact.Iterator->transferRegister(Add, false, false);
    Store(Fact, CursorFirst ? Cursor : Remaining, CursorFirst ? 6 : 7);
    ASSERT_TRUE(Fact.hasIteratorCells());
    Store(Fact, CursorFirst ? Remaining : Cursor, CursorFirst ? 7 : 6);
    ASSERT_TRUE(Fact.hasIteratorCells());
    EXPECT_FALSE(Fact.Iterator->CanSkipNext);
  }
}

TEST(SBFCallXContexts, MatchedShortCopyKeepsForwardWordAndByteOrder) {
  for (bool Overlap : {false, true}) {
    SCOPED_TRACE(Overlap);
    std::vector<test::EncodedInstruction> Text;
    const auto Address = [&](unsigned R, int Offset) {
      Text.push_back(encode(Opcode::MOV64_REG, R, 10));
      Text.push_back(encode(Opcode::ADD64_IMM, R, 0, 0, Offset));
    };
    std::vector<size_t> Calls;
    const auto Copy = [&](int Destination, unsigned Length) {
      Address(1, Destination);
      Address(2, -160);
      Text.push_back(encode(Opcode::MOV64_IMM, 3, 0, 0, Length));
      Calls.push_back(Text.size());
      Text.push_back({});
    };
    for (unsigned I = 0; I < kCallXContextSpecializationsPerEntry; ++I)
      Copy(-512 - static_cast<int>(I) * 32, 8);
    const size_t FirstLiteral = Text.size();
    Text.resize(Text.size() + 2);
    Text.push_back(encode(Opcode::ST_DW_REG, 10, 4, -160));
    const size_t OtherLiteral = Text.size();
    Text.resize(Text.size() + 2);
    Text.push_back(encode(Opcode::ST_DW_REG, 10, 4, -152));
    Text.push_back(encode(Opcode::ST_DW_REG, 10, 4, -144));
    Text.push_back(encode(Opcode::ST_DW_IMM, 10, 0, -136, 0x5a));
    const int Destination = Overlap ? -152 : -256;
    Copy(Destination, 27);
    Text.push_back(encode(Opcode::LD_B_REG, 7, 10, Destination + 24));
    Text.push_back(encode(Opcode::LD_DW_REG, 4, 10, Destination + 16));
    const size_t Indirect = Text.size();
    Text.push_back(encode(Opcode::CALL_REG, 4));
    Text.push_back(encode(Opcode::LSH64_IMM, 7, 0, 0, 8));
    Text.push_back(encode(Opcode::OR64_REG, 0, 7));
    Text.push_back(encode(Opcode::EXIT));
    const size_t First = Text.size();
    Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Other = Text.size();
    Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 84));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Helper = Text.size();
    Text.insert(Text.end(), {encode(Opcode::MOV64_REG, 6, 1),
                             encode(Opcode::MOV64_REG, 4, 3),
                             encode(Opcode::RSH64_IMM, 4, 0, 0, 3),
                             encode(Opcode::MOV64_REG, 1, 4),
                             encode(Opcode::MUL64_IMM, 1, 0, 0, -7),
                             encode(Opcode::ADD64_REG, 1, 3),
                             encode(Opcode::JGT64_IMM, 1, 0, 24, 15),
                             encode(Opcode::MOV64_IMM, 1),
                             encode(Opcode::MOV64_IMM, 5, 0, 0, 8),
                             encode(Opcode::JGT64_REG, 5, 3, 11),
                             encode(Opcode::MOV64_IMM, 1),
                             encode(Opcode::MOV64_IMM, 5),
                             encode(Opcode::MOV64_REG, 0, 6),
                             encode(Opcode::ADD64_REG, 0, 1),
                             encode(Opcode::MOV64_REG, 7, 2),
                             encode(Opcode::ADD64_REG, 7, 1),
                             encode(Opcode::LD_DW_REG, 7, 7),
                             encode(Opcode::ST_DW_REG, 0, 7),
                             encode(Opcode::ADD64_IMM, 1, 0, 0, 8),
                             encode(Opcode::ADD64_IMM, 5, 0, 0, 1),
                             encode(Opcode::JGT64_REG, 4, 5, -9),
                             encode(Opcode::JSGE64_REG, 1, 3, 11),
                             encode(Opcode::MOV64_REG, 4, 6),
                             encode(Opcode::ADD64_REG, 4, 1),
                             encode(Opcode::MOV64_REG, 5, 2),
                             encode(Opcode::ADD64_REG, 5, 1),
                             encode(Opcode::LD_B_REG, 5, 5),
                             encode(Opcode::ST_B_REG, 4, 5),
                             encode(Opcode::ADD64_IMM, 1, 0, 0, 1),
                             encode(Opcode::JSGT64_REG, 3, 1, -8),
                             encode(Opcode::JA, 0, 0, 2),
                             encode(Opcode::MOV64_REG, 1, 6),
                             encode(Opcode::CALL_IMM, 0, 0, 0,
                                    getSyscallInfo(Syscall::Memcpy)->Hash),
                             encode(Opcode::MOV64_REG, 0, 6),
                             encode(Opcode::EXIT)});
    for (size_t Slot : Calls)
      Text[Slot] = encode(Opcode::CALL_IMM, 0, 1, 0, Helper - Slot - 1);
    const auto FirstAddress = test::loadImm64(4, kBytecodeStart + First * 8);
    const auto OtherAddress = test::loadImm64(4, kBytecodeStart + Other * 8);
    std::copy(FirstAddress.begin(), FirstAddress.end(),
              Text.begin() + FirstLiteral);
    std::copy(OtherAddress.begin(), OtherAddress.end(),
              Text.begin() + OtherLiteral);
    auto Program = analyze(test::makeImage(Text, {}));
    ASSERT_TRUE(static_cast<bool>(Program))
        << llvm::toString(Program.takeError());
    auto Raw = executeRaw(*Program, ExecutionEnvironment{});
    ASSERT_TRUE(static_cast<bool>(Raw)) << llvm::toString(Raw.takeError());
    ASSERT_EQ(Raw->Status, ExecutionStatus::Returned) << Raw->Error;
    const uint64_t Tail = Overlap ? (kBytecodeStart + First * 8) & 255 : 0x5a;
    EXPECT_EQ(Raw->ReturnValue, (Tail << 8) | (Overlap ? 42 : 84));
    auto Report = recoverCallXContexts(*Program);
    ASSERT_TRUE(static_cast<bool>(Report))
        << llvm::toString(Report.takeError());
    EXPECT_TRUE(llvm::any_of(Report->SummaryEdges, [&](const auto &Edge) {
      return Edge.CallerSlot == Calls.back() &&
             Edge.InstantiatedMemoryPathStores == 6 &&
             !Edge.InstantiatedCopySlot;
    }));
    EXPECT_TRUE(llvm::any_of(Report->Contexts, [&](const auto &Site) {
      return Site.CallXSlot == Indirect &&
             Site.TargetSlot == (Overlap ? First : Other);
    }));
    EXPECT_FALSE(llvm::any_of(Report->Contexts, [&](const auto &Site) {
      return Site.CallXSlot == Indirect &&
             Site.TargetSlot == (Overlap ? Other : First);
    }));
  }
}

TEST(SBFCallXContexts, BoundedCopyReplaysFormalWriteWithoutSourceBytes) {
  std::vector<test::EncodedInstruction> Text;
  Text.push_back(encode(Opcode::MOV64_REG, 1, 10));
  Text.push_back(encode(Opcode::ADD64_IMM, 1, 0, 0, -128));
  const size_t OuterCall = Text.size();
  Text.push_back({});
  Text.push_back(encode(Opcode::LD_DW_REG, 4, 10, -128));
  const size_t CallX = Text.size();
  Text.push_back(encode(Opcode::CALL_REG, 4));
  Text.push_back(encode(Opcode::EXIT));
  const size_t Outer = Text.size();
  Text.push_back(encode(Opcode::MOV64_REG, 6, 1));
  Text.push_back(encode(Opcode::MOV64_REG, 2, 10));
  Text.push_back(encode(Opcode::ADD64_IMM, 2, 0, 0, -600));
  Text.push_back(encode(Opcode::MOV64_REG, 1, 6));
  Text.push_back(encode(Opcode::MOV64_IMM, 3, 0, 0, 24));
  const size_t CopyCall = Text.size();
  Text.push_back({});
  Text.push_back(encode(Opcode::EXIT));
  const size_t Copy = Text.size();
  const size_t DifferentLength = Text.size();
  Text.push_back({});
  Text.push_back(encode(Opcode::LD_DW_REG, 4, 2));
  Text.push_back(encode(Opcode::ST_DW_REG, 1, 4));
  Text.push_back(encode(Opcode::LD_DW_REG, 4, 2, 8));
  Text.push_back(encode(Opcode::ST_DW_REG, 1, 4, 8));
  Text.push_back(encode(Opcode::MOV64_IMM, 0));
  Text.push_back(encode(Opcode::EXIT));
  const size_t CopySyscall = Text.size();
  Text.push_back(encode(Opcode::CALL_IMM, 0, 0, 0,
                        getSyscallInfo(Syscall::Memmove)->Hash));
  Text.push_back(encode(Opcode::EXIT));
  Text[OuterCall] = encode(Opcode::CALL_IMM, 0, 1, 0, Outer - OuterCall - 1);
  Text[CopyCall] = encode(Opcode::CALL_IMM, 0, 1, 0, Copy - CopyCall - 1);
  Text[DifferentLength] =
      encode(Opcode::JNE64_IMM, 3, 0, CopySyscall - DifferentLength - 1, 16);

  auto Program = analyze(test::makeImage(Text, {}));
  ASSERT_TRUE(static_cast<bool>(Program))
      << llvm::toString(Program.takeError());
  auto Report = recoverCallXContexts(*Program);
  ASSERT_TRUE(static_cast<bool>(Report)) << llvm::toString(Report.takeError());
  EXPECT_TRUE(std::any_of(Report->SummaryEdges.begin(),
                          Report->SummaryEdges.end(), [&](const auto &Edge) {
                            return Edge.CallerSlot == CopyCall &&
                                   Edge.InstantiatedCopySlot == CopySyscall &&
                                   Edge.InstantiatedCopyBytes == 24;
                          }));
  EXPECT_FALSE(std::any_of(
      Report->Contexts.begin(), Report->Contexts.end(), [&](const auto &Site) {
        return Site.CallXSlot == CallX && Site.TargetSlot.has_value();
      }));
}

TEST(SBFCallXContexts, BoundedCopyReplaysJoinedFormalOffsets) {
  for (bool SameFormal : {false, true}) {
    SCOPED_TRACE(SameFormal);
    std::vector<test::EncodedInstruction> Text;
    const size_t OuterCall = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::LD_DW_REG, 4, 10, -8));
    Text.push_back(encode(Opcode::CALL_REG, 4));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Outer = Text.size();
    Text.push_back(encode(Opcode::MOV64_REG, 6, 3));
    const size_t ChooseSecond = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::MOV64_REG, 1, 6));
    Text.push_back(encode(Opcode::ADD64_IMM, 1, 0, 0, 65));
    const size_t Join = Text.size();
    Text.push_back({});
    const size_t Second = Text.size();
    Text.push_back(encode(Opcode::MOV64_REG, 1, SameFormal ? 6 : 4));
    Text.push_back(encode(Opcode::ADD64_IMM, 1, 0, 0, 81));
    const size_t CopyArguments = Text.size();
    Text.push_back(encode(Opcode::MOV64_REG, 2, 10));
    Text.push_back(encode(Opcode::ADD64_IMM, 2, 0, 0, -32));
    Text.push_back(encode(Opcode::MOV64_IMM, 3, 0, 0, 24));
    const size_t CopyCall = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::EXIT));
    const size_t Copy = Text.size();
    const size_t DifferentLength = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::LD_DW_REG, 4, 2));
    Text.push_back(encode(Opcode::ST_DW_REG, 1, 4));
    Text.push_back(encode(Opcode::LD_DW_REG, 4, 2, 8));
    Text.push_back(encode(Opcode::ST_DW_REG, 1, 4, 8));
    Text.push_back(encode(Opcode::MOV64_IMM, 0));
    Text.push_back(encode(Opcode::EXIT));
    const size_t CopySyscall = Text.size();
    Text.push_back(encode(Opcode::CALL_IMM, 0, 0, 0,
                          getSyscallInfo(Syscall::Memmove)->Hash));
    Text.push_back(encode(Opcode::EXIT));
    Text[OuterCall] = encode(Opcode::CALL_IMM, 0, 1, 0, Outer - OuterCall - 1);
    Text[ChooseSecond] =
        encode(Opcode::JNE64_IMM, 2, 0, Second - ChooseSecond - 1, 0);
    Text[Join] = encode(Opcode::JA, 0, 0, CopyArguments - Join - 1);
    Text[CopyCall] = encode(Opcode::CALL_IMM, 0, 1, 0, Copy - CopyCall - 1);
    Text[DifferentLength] =
        encode(Opcode::JNE64_IMM, 3, 0, CopySyscall - DifferentLength - 1, 16);

    auto Program = analyze(test::makeImage(Text, {}));
    ASSERT_TRUE(static_cast<bool>(Program))
        << llvm::toString(Program.takeError());
    auto Report = recoverCallXContexts(*Program);
    ASSERT_TRUE(static_cast<bool>(Report))
        << llvm::toString(Report.takeError());
    const auto Summary =
        std::find_if(Report->Summaries.begin(), Report->Summaries.end(),
                     [&](const auto &Item) {
                       return Item.EntrySlot == Outer && Item.GeneralizedInputs;
                     });
    ASSERT_NE(Summary, Report->Summaries.end()) << Report->Summaries.size();
    EXPECT_EQ(Summary->MayWriteUnknownMemory, !SameFormal);
    const auto Covers = [&](int64_t Offset) {
      return std::any_of(
          Summary->MemoryWrites.begin(), Summary->MemoryWrites.end(),
          [&](const auto &Write) {
            return Write.Base == CallXMemoryWriteBase::InputRegister &&
                   Write.Register == 3 && Write.Offset <= Offset &&
                   Offset + 24 <= Write.Offset + int64_t(Write.Size);
          });
    };
    if (SameFormal) {
      EXPECT_TRUE(Covers(65));
      EXPECT_TRUE(Covers(81));
    }
    EXPECT_EQ(std::any_of(Report->SummaryEdges.begin(),
                          Report->SummaryEdges.end(),
                          [&](const auto &Edge) {
                            return Edge.CallerSummaryID == Summary->ID &&
                                   Edge.CallerSlot == CopyCall &&
                                   Edge.InstantiatedCopySlot == CopySyscall &&
                                   Edge.InstantiatedCopyBytes == 24;
                          }),
              SameFormal);
  }
}

TEST(SBFCallXContexts, EmptyCheckedInputBoundsInstructionLengthUntilWrite) {
  for (bool AssumeValidInput : {false, true})
    for (bool MutateLength : {false, true}) {
      SCOPED_TRACE(AssumeValidInput);
      SCOPED_TRACE(MutateLength);
      std::vector<test::EncodedInstruction> Text;
      const auto Literal = [&](unsigned Register, uint64_t Value) {
        const size_t Slot = Text.size();
        const auto Encoded = test::loadImm64(Register, Value);
        Text.insert(Text.end(), Encoded.begin(), Encoded.end());
        return Slot;
      };
      Literal(6, kInputStart);
      Text.push_back(encode(Opcode::LD_DW_REG, 7, 6));
      const size_t Empty = Text.size();
      Text.push_back({});
      Text.push_back(encode(Opcode::EXIT));
      const size_t EmptyBody = Text.size();
      if (MutateLength)
        Text.push_back(
            encode(Opcode::ST_DW_IMM, 6, 0, 8, kMaxInstructionDataSize + 1));
      Text.push_back(encode(Opcode::MOV64_REG, 1, 6));
      Text.push_back(encode(Opcode::ADD64_IMM, 1, 0, 0, 8));
      Text.push_back(encode(Opcode::LD_DW_REG, 1, 1));
      const size_t TooLong = Text.size();
      Text.push_back({});
      const size_t GoodLiteral = Literal(4, 0);
      const size_t Join = Text.size();
      Text.push_back({});
      const size_t BadLiteral = Literal(4, 0);
      const size_t CallX = Text.size();
      Text.push_back(encode(Opcode::CALL_REG, 4));
      Text.push_back(encode(Opcode::EXIT));
      const size_t Good = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
      Text.push_back(encode(Opcode::EXIT));
      const size_t Bad = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
      Text.push_back(encode(Opcode::EXIT));
      Text[Empty] = encode(Opcode::JEQ64_IMM, 7, 0, EmptyBody - Empty - 1, 0);
      Text[TooLong] = encode(Opcode::JGT64_IMM, 1, 0, BadLiteral - TooLong - 1,
                             kMaxInstructionDataSize);
      Text[Join] = encode(Opcode::JA, 0, 0, CallX - Join - 1);
      for (auto [Slot, Target] :
           {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
        const auto Encoded = test::loadImm64(4, kBytecodeStart + Target * 8);
        std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
      }
      auto Program = analyze(test::makeImage(Text, {}));
      ASSERT_TRUE(static_cast<bool>(Program))
          << llvm::toString(Program.takeError());
      auto Report = recoverCallXContexts(*Program, {AssumeValidInput});
      ASSERT_TRUE(static_cast<bool>(Report))
          << llvm::toString(Report.takeError());
      bool SawGood = false, SawBad = false;
      for (const auto &Site : Report->Contexts) {
        if (!Site.IsRootContext || Site.EntryPrefixOnly ||
            Site.GeneralizedInputs || Site.CallXSlot != CallX)
          continue;
        SawGood |= Site.TargetSlot == Good;
        SawBad |= Site.TargetSlot == Bad;
        for (const auto &Value : Site.TargetValueAlternatives.values()) {
          if (Value.ValueKind != RegisterValue::Kind::Constant)
            continue;
          SawGood |= Value.Value == kBytecodeStart + Good * kInstructionSize;
          SawBad |= Value.Value == kBytecodeStart + Bad * kInstructionSize;
        }
      }
      EXPECT_TRUE(SawGood);
      EXPECT_EQ(SawBad, !AssumeValidInput || MutateLength);
    }
}

TEST(SBFCallXContexts, ValidatedAccountCountSurvivesSpillAndLeafCall) {
  std::vector<test::EncodedInstruction> Text;
  const auto Literal = [&](unsigned Register, uint64_t Value) {
    const size_t Slot = Text.size();
    const auto Encoded = test::loadImm64(Register, Value);
    Text.insert(Text.end(), Encoded.begin(), Encoded.end());
    return Slot;
  };
  Literal(6, kInputStart);
  Text.push_back(encode(Opcode::LD_DW_REG, 7, 6));
  Text.push_back(encode(Opcode::ST_DW_REG, 10, 7, -16));
  const size_t LeafCall = Text.size();
  Text.push_back({});
  Text.push_back(encode(Opcode::LD_DW_REG, 2, 10, -16));
  const size_t Empty = Text.size();
  Text.push_back({});
  Text.push_back(encode(Opcode::LD_B_REG, 3, 6, 8));
  const size_t WrongMarker = Text.size();
  Text.push_back({});
  const size_t GoodLiteral = Literal(4, 0);
  const size_t Join = Text.size();
  Text.push_back({});
  const size_t BadLiteral = Literal(4, 0);
  const size_t CallX = Text.size();
  Text.push_back(encode(Opcode::CALL_REG, 4));
  const size_t Exit = Text.size();
  Text.push_back(encode(Opcode::EXIT));
  const size_t Good = Text.size();
  Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
  Text.push_back(encode(Opcode::EXIT));
  const size_t Bad = Text.size();
  Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
  Text.push_back(encode(Opcode::EXIT));
  const size_t Leaf = Text.size();
  Text.push_back(encode(Opcode::ST_DW_IMM, 10, 0, -8, 0));
  Text.push_back(encode(Opcode::EXIT));
  Text[LeafCall] = encode(Opcode::CALL_IMM, 0, 1, 0, Leaf - LeafCall - 1);
  Text[Empty] = encode(Opcode::JEQ64_IMM, 2, 0, Exit - Empty - 1, 0);
  Text[WrongMarker] =
      encode(Opcode::JNE64_IMM, 3, 0, BadLiteral - WrongMarker - 1, 255);
  Text[Join] = encode(Opcode::JA, 0, 0, CallX - Join - 1);
  for (auto [Slot, Target] :
       {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
    const auto Encoded = test::loadImm64(4, kBytecodeStart + Target * 8);
    std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
  }
  auto Program = analyze(test::makeImage(Text, {}));
  ASSERT_TRUE(static_cast<bool>(Program))
      << llvm::toString(Program.takeError());
  auto Report = recoverCallXContexts(*Program, {true});
  ASSERT_TRUE(static_cast<bool>(Report)) << llvm::toString(Report.takeError());
  bool SawSpecializedGood = false, SawSpecializedBad = false;
  for (const auto &Site : Report->Contexts) {
    if (!Site.IsRootContext || Site.EntryPrefixOnly ||
        Site.CallXSlot != CallX || Site.GeneralizedInputs)
      continue;
    SawSpecializedGood |= Site.TargetSlot == Good;
    SawSpecializedBad |= Site.TargetSlot == Bad;
    for (const auto &Value : Site.TargetValueAlternatives.values()) {
      if (Value.ValueKind != RegisterValue::Kind::Constant)
        continue;
      SawSpecializedGood |=
          Value.Value == kBytecodeStart + Good * kInstructionSize;
      SawSpecializedBad |=
          Value.Value == kBytecodeStart + Bad * kInstructionSize;
    }
  }
  EXPECT_TRUE(SawSpecializedGood);
  EXPECT_FALSE(SawSpecializedBad);
}

TEST(SBFCallXContexts, ValidatedCountGuardBoundsOtherOperand) {
  std::vector<test::EncodedInstruction> Text;
  const auto Literal = [&](unsigned Register, uint64_t Value) {
    const size_t Slot = Text.size();
    const auto Encoded = test::loadImm64(Register, Value);
    Text.insert(Text.end(), Encoded.begin(), Encoded.end());
    return Slot;
  };
  Literal(6, kInputStart);
  Text.push_back(encode(Opcode::LD_DW_REG, 7, 6));
  Text.push_back(encode(Opcode::ST_DW_REG, 10, 7, -16));
  Text.push_back(encode(Opcode::LD_DW_REG, 1, 10, -16));
  Text.push_back(encode(Opcode::LD_DW_REG, 2, 6, 32));
  const size_t WithinCount = Text.size();
  Text.push_back({});
  const size_t Exit = Text.size();
  Text.push_back(encode(Opcode::EXIT));
  const size_t TooLarge = Text.size();
  Text.push_back({});
  const size_t GoodLiteral = Literal(4, 0);
  const size_t Join = Text.size();
  Text.push_back({});
  const size_t BadLiteral = Literal(4, 0);
  const size_t CallX = Text.size();
  Text.push_back(encode(Opcode::CALL_REG, 4));
  Text.push_back(encode(Opcode::EXIT));
  const size_t Good = Text.size();
  Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
  Text.push_back(encode(Opcode::EXIT));
  const size_t Bad = Text.size();
  Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
  Text.push_back(encode(Opcode::EXIT));
  Text[WithinCount] =
      encode(Opcode::JGT64_REG, 1, 2, TooLarge - WithinCount - 1);
  Text[TooLarge] =
      encode(Opcode::JGE64_IMM, 2, 0, BadLiteral - TooLarge - 1, 255);
  Text[Join] = encode(Opcode::JA, 0, 0, CallX - Join - 1);
  for (auto [Slot, Target] :
       {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
    const auto Encoded = test::loadImm64(4, kBytecodeStart + Target * 8);
    std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
  }
  auto Program = analyze(test::makeImage(Text, {}));
  ASSERT_TRUE(static_cast<bool>(Program))
      << llvm::toString(Program.takeError());
  auto Report = recoverCallXContexts(*Program, {true});
  ASSERT_TRUE(static_cast<bool>(Report)) << llvm::toString(Report.takeError());
  bool SawGood = false, SawBad = false;
  for (const auto &Site : Report->Contexts) {
    if (!Site.IsRootContext || Site.EntryPrefixOnly ||
        Site.CallXSlot != CallX || Site.GeneralizedInputs)
      continue;
    SawGood |= Site.TargetSlot == Good;
    SawBad |= Site.TargetSlot == Bad;
    for (const auto &Value : Site.TargetValueAlternatives.values()) {
      if (Value.ValueKind != RegisterValue::Kind::Constant)
        continue;
      SawGood |= Value.Value == kBytecodeStart + Good * kInstructionSize;
      SawBad |= Value.Value == kBytecodeStart + Bad * kInstructionSize;
    }
  }
  EXPECT_TRUE(SawGood);
  EXPECT_FALSE(SawBad);
}

TEST(SBFCallXContexts, ValidatedCountKeepsLoopIndexBelowCount) {
  for (bool MutateCount : {false, true}) {
    for (bool Spilled : {false, true}) {
      SCOPED_TRACE(MutateCount);
      SCOPED_TRACE(Spilled);
      std::vector<test::EncodedInstruction> Text;
      const auto Literal = [&](unsigned Register, uint64_t Value) {
        const size_t Slot = Text.size();
        const auto Encoded = test::loadImm64(Register, Value);
        Text.insert(Text.end(), Encoded.begin(), Encoded.end());
        return Slot;
      };
      Literal(6, kInputStart);
      Text.push_back(encode(Opcode::LD_DW_REG, 7, 6));
      const size_t Empty = Text.size();
      Text.push_back({});
      if (MutateCount)
        Text.push_back(encode(Opcode::ST_DW_IMM, 6, 0, 0, 0));
      const unsigned Index = Spilled ? 2 : 8;
      Text.push_back(encode(Opcode::MOV64_IMM, Index));
      if (Spilled)
        Text.push_back(encode(Opcode::ST_DW_REG, 10, Index, -16));
      const size_t Loop = Text.size();
      if (Spilled)
        Text.push_back(encode(Opcode::LD_DW_REG, Index, 10, -16));
      Text.push_back(encode(Opcode::LD_DW_REG, 1, 6));
      const size_t BeforeCount = Text.size();
      Text.push_back({});
      const size_t BadLiteral = Literal(4, 0);
      const size_t Join = Text.size();
      Text.push_back({});
      const size_t GoodLiteral = Literal(4, 0);
      const size_t CallX = Text.size();
      Text.push_back(encode(Opcode::CALL_REG, 4));
      if (Spilled)
        Text.push_back(encode(Opcode::LD_DW_REG, Index, 10, -16));
      Text.push_back(encode(Opcode::ADD64_IMM, Index, 0, 0, 1));
      if (Spilled)
        Text.push_back(encode(Opcode::ST_DW_REG, 10, Index, -16));
      const size_t Backedge = Text.size();
      Text.push_back({});
      const size_t Exit = Text.size();
      Text.push_back(encode(Opcode::EXIT));
      const size_t Good = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
      Text.push_back(encode(Opcode::EXIT));
      const size_t Bad = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
      Text.push_back(encode(Opcode::EXIT));
      Text[Empty] = encode(Opcode::JEQ64_IMM, 7, 0, Exit - Empty - 1, 0);
      Text[BeforeCount] =
          encode(Opcode::JNE64_REG, Index, 1, GoodLiteral - BeforeCount - 1);
      Text[Join] = encode(Opcode::JA, 0, 0, CallX - Join - 1);
      Text[Backedge] = encode(Opcode::JGT64_REG, 7, Index, Loop - Backedge - 1);
      for (auto [Slot, Target] :
           {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
        const auto Encoded = test::loadImm64(4, kBytecodeStart + Target * 8);
        std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
      }
      auto Program = analyze(test::makeImage(Text, {}));
      ASSERT_TRUE(static_cast<bool>(Program))
          << llvm::toString(Program.takeError());
      auto Report = recoverCallXContexts(*Program, {true});
      ASSERT_TRUE(static_cast<bool>(Report))
          << llvm::toString(Report.takeError());
      bool SawGood = false, SawBad = false;
      for (const auto &Site : Report->Contexts) {
        if (!Site.IsRootContext || Site.EntryPrefixOnly ||
            Site.GeneralizedInputs || Site.CallXSlot != CallX)
          continue;
        SawGood |= Site.TargetSlot == Good;
        SawBad |= Site.TargetSlot == Bad;
        for (const auto &Value : Site.TargetValueAlternatives.values()) {
          if (Value.ValueKind != RegisterValue::Kind::Constant)
            continue;
          SawGood |= Value.Value == kBytecodeStart + Good * kInstructionSize;
          SawBad |= Value.Value == kBytecodeStart + Bad * kInstructionSize;
        }
      }
      if (MutateCount)
        EXPECT_TRUE(SawBad);
      else {
        EXPECT_TRUE(SawGood);
        EXPECT_FALSE(SawBad);
      }
    }
  }
}

TEST(SBFCallXContexts, ValidatedCountKeepsEarlierIndexBelowCount) {
  for (bool MutateCount : {false, true}) {
    for (bool Spilled : {false, true}) {
      SCOPED_TRACE(MutateCount);
      SCOPED_TRACE(Spilled);
      std::vector<test::EncodedInstruction> Text;
      const auto Literal = [&](unsigned Register, uint64_t Value) {
        const size_t Slot = Text.size();
        const auto Encoded = test::loadImm64(Register, Value);
        Text.insert(Text.end(), Encoded.begin(), Encoded.end());
        return Slot;
      };
      Literal(6, kInputStart);
      Text.push_back(encode(Opcode::LD_DW_REG, 7, 6));
      const size_t Empty = Text.size();
      Text.push_back({});
      Text.push_back(encode(Opcode::MOV64_IMM, 8));
      const size_t Loop = Text.size();
      Text.push_back(encode(Opcode::LD_DW_REG, 2, 6, 32));
      const size_t Earlier = Text.size();
      Text.push_back({});
      const size_t Next = Text.size();
      Text.push_back({});
      const size_t Prefix = Text.size();
      if (MutateCount)
        Text.push_back(encode(Opcode::ST_DW_IMM, 6, 0, 0, 0));
      size_t LeafCall = 0;
      if (Spilled) {
        Text.push_back(encode(Opcode::ST_DW_REG, 10, 2, -16));
        LeafCall = Text.size();
        Text.push_back({});
        Text.push_back(encode(Opcode::LD_DW_REG, 2, 10, -16));
      }
      Text.push_back(encode(Opcode::MOV64_REG, 3, 2));
      Text.push_back(encode(Opcode::MUL64_IMM, 3, 0, 0, 48));
      const size_t ScaledTooFar = Text.size();
      Text.push_back({});
      Text.push_back(encode(Opcode::LD_DW_REG, 1, 6));
      const size_t AgainstCount = Text.size();
      Text.push_back({});
      const size_t GoodLiteral = Literal(4, 0);
      const size_t Join = Text.size();
      Text.push_back({});
      const size_t BadLiteral = Literal(4, 0);
      const size_t CallX = Text.size();
      Text.push_back(encode(Opcode::CALL_REG, 4));
      const size_t Increment = Text.size();
      Text.push_back(encode(Opcode::ADD64_IMM, 8, 0, 0, 1));
      const size_t Backedge = Text.size();
      Text.push_back({});
      const size_t Exit = Text.size();
      Text.push_back(encode(Opcode::EXIT));
      const size_t Good = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
      Text.push_back(encode(Opcode::EXIT));
      const size_t Bad = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
      Text.push_back(encode(Opcode::EXIT));
      if (Spilled) {
        const size_t Leaf = Text.size();
        Text.push_back(encode(Opcode::ST_DW_IMM, 10, 0, -8, 0));
        Text.push_back(encode(Opcode::EXIT));
        Text[LeafCall] = encode(Opcode::CALL_IMM, 0, 1, 0, Leaf - LeafCall - 1);
      }
      Text[Empty] = encode(Opcode::JEQ64_IMM, 7, 0, Exit - Empty - 1, 0);
      Text[Earlier] = encode(Opcode::JGT64_REG, 8, 2, Prefix - Earlier - 1);
      Text[Next] = encode(Opcode::JA, 0, 0, Increment - Next - 1);
      Text[AgainstCount] =
          encode(Opcode::JEQ64_REG, 2, 1, BadLiteral - AgainstCount - 1);
      Text[ScaledTooFar] =
          encode(Opcode::JGT64_IMM, 3, 0, BadLiteral - ScaledTooFar - 1,
                 (kMaxInstructionAccountCount - 1) * 48);
      Text[Join] = encode(Opcode::JA, 0, 0, CallX - Join - 1);
      Text[Backedge] = encode(Opcode::JGT64_REG, 7, 8, Loop - Backedge - 1);
      for (auto [Slot, Target] :
           {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
        const auto Encoded = test::loadImm64(4, kBytecodeStart + Target * 8);
        std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
      }
      auto Program = analyze(test::makeImage(Text, {}));
      ASSERT_TRUE(static_cast<bool>(Program))
          << llvm::toString(Program.takeError());
      auto Report = recoverCallXContexts(*Program, {true});
      ASSERT_TRUE(static_cast<bool>(Report))
          << llvm::toString(Report.takeError());
      bool SawGood = false, SawBad = false;
      for (const auto &Site : Report->Contexts) {
        if (!Site.IsRootContext || Site.EntryPrefixOnly ||
            Site.GeneralizedInputs || Site.CallXSlot != CallX)
          continue;
        SawGood |= Site.TargetSlot == Good;
        SawBad |= Site.TargetSlot == Bad;
        for (const auto &Value : Site.TargetValueAlternatives.values()) {
          if (Value.ValueKind != RegisterValue::Kind::Constant)
            continue;
          SawGood |= Value.Value == kBytecodeStart + Good * kInstructionSize;
          SawBad |= Value.Value == kBytecodeStart + Bad * kInstructionSize;
        }
      }
      if (MutateCount)
        EXPECT_TRUE(SawBad);
      else {
        EXPECT_TRUE(SawGood);
        EXPECT_FALSE(SawBad);
      }
    }
  }
}

TEST(SBFCallXContexts, ValidatedHeaderCursorBoundsLaterDataLength) {
  for (bool AssumeValidInput : {false, true})
    for (bool MutateFutureLength : {false, true}) {
      SCOPED_TRACE(AssumeValidInput);
      SCOPED_TRACE(MutateFutureLength);
      std::vector<test::EncodedInstruction> Text;
      const auto Literal = [&](unsigned Register, uint64_t Value) {
        const size_t Slot = Text.size();
        const auto Encoded = test::loadImm64(Register, Value);
        Text.insert(Text.end(), Encoded.begin(), Encoded.end());
        return Slot;
      };
      Literal(6, kInputStart);
      Text.push_back(encode(Opcode::LD_DW_REG, 7, 6));
      const size_t Empty = Text.size();
      Text.push_back({});
      Text.push_back(encode(Opcode::MOV64_IMM, 8, 0, 0, 8));
      Text.push_back(encode(Opcode::MOV64_IMM, 9));
      const size_t Loop = Text.size();
      Text.push_back(encode(Opcode::MOV64_REG, 3, 6));
      Text.push_back(encode(Opcode::ADD64_REG, 3, 8));
      if (MutateFutureLength) {
        const size_t First = Text.size();
        Text.push_back({});
        Text.push_back(encode(Opcode::ST_DW_IMM, 3, 0, 80,
                              kMaxProgramAccountDataSize + 1));
        const size_t After = Text.size();
        Text[First] = encode(Opcode::JEQ64_IMM, 9, 0, After - First - 1);
      }
      Text.push_back(encode(Opcode::LD_B_REG, 1, 3));
      const size_t IsOriginal = Text.size();
      Text.push_back({});
      const size_t Duplicate = Text.size();
      Text.push_back({});
      const size_t Original = Text.size();
      Text.push_back(encode(Opcode::LD_DW_REG, 5, 3, 80));
      const size_t TooLong = Text.size();
      Text.push_back({});
      const size_t GoodLiteral = Literal(4, 0);
      const size_t Join = Text.size();
      Text.push_back({});
      const size_t BadLiteral = Literal(4, 0);
      const size_t AfterLiteral = Text.size();
      Text.push_back(encode(Opcode::ST_W_REG, 3, 5, 4));
      Text.push_back(encode(Opcode::ADD64_REG, 8, 5));
      Text.push_back(encode(Opcode::ADD64_IMM, 8, 0, 0, 10335));
      Text.push_back(encode(Opcode::AND64_IMM, 8, 0, 0, -8));
      const size_t CallX = Text.size();
      Text.push_back(encode(Opcode::CALL_REG, 4));
      const size_t Advance = Text.size();
      Text.push_back(encode(Opcode::ADD64_IMM, 8, 0, 0, 8));
      Text.push_back(encode(Opcode::ADD64_IMM, 9, 0, 0, 1));
      const size_t Backedge = Text.size();
      Text.push_back({});
      const size_t Exit = Text.size();
      Text.push_back(encode(Opcode::EXIT));
      const size_t Good = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
      Text.push_back(encode(Opcode::EXIT));
      const size_t Bad = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
      Text.push_back(encode(Opcode::EXIT));
      Text[Empty] = encode(Opcode::JEQ64_IMM, 7, 0, Exit - Empty - 1);
      Text[IsOriginal] =
          encode(Opcode::JEQ64_IMM, 1, 0, Original - IsOriginal - 1, 255);
      Text[Duplicate] = encode(Opcode::JA, 0, 0, Advance - Duplicate - 1);
      Text[TooLong] = encode(Opcode::JGT64_IMM, 5, 0, BadLiteral - TooLong - 1,
                             kMaxProgramAccountDataSize);
      Text[Join] = encode(Opcode::JA, 0, 0, AfterLiteral - Join - 1);
      Text[Backedge] = encode(Opcode::JGT64_REG, 7, 9, Loop - Backedge - 1);
      for (auto [Slot, Target] :
           {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
        const auto Encoded = test::loadImm64(4, kBytecodeStart + Target * 8);
        std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
      }
      auto Program = analyze(test::makeImage(Text, {}));
      ASSERT_TRUE(static_cast<bool>(Program))
          << llvm::toString(Program.takeError());
      auto Report = recoverCallXContexts(*Program, {AssumeValidInput});
      ASSERT_TRUE(static_cast<bool>(Report))
          << llvm::toString(Report.takeError());
      bool SawGood = false, SawBad = false;
      for (const auto &Site : Report->Contexts) {
        if (!Site.IsRootContext || Site.EntryPrefixOnly ||
            Site.GeneralizedInputs || Site.CallXSlot != CallX)
          continue;
        SawGood |= Site.TargetSlot == Good;
        SawBad |= Site.TargetSlot == Bad;
        for (const auto &Value : Site.TargetValueAlternatives.values()) {
          if (Value.ValueKind != RegisterValue::Kind::Constant)
            continue;
          SawGood |= Value.Value == kBytecodeStart + Good * kInstructionSize;
          SawBad |= Value.Value == kBytecodeStart + Bad * kInstructionSize;
        }
      }
      EXPECT_TRUE(SawGood);
      EXPECT_EQ(SawBad, !AssumeValidInput || MutateFutureLength);
    }
}

TEST(SBFCallXContexts, ValidatedFirstAccountFieldsRequireIntactInput) {
  for (unsigned Mutation : {0u, 1u, 2u, 3u, 4u}) {
    SCOPED_TRACE(Mutation);
    const bool GuestMutation = Mutation == 1 || Mutation == 2;
    const bool InvalidatesMetadata = GuestMutation || Mutation == 4;
    std::vector<test::EncodedInstruction> Text;
    const auto Literal = [&](unsigned Register, uint64_t Value) {
      const size_t Slot = Text.size();
      const auto Encoded = test::loadImm64(Register, Value);
      Text.insert(Text.end(), Encoded.begin(), Encoded.end());
      return Slot;
    };
    Literal(6, kInputStart);
    Text.push_back(encode(Opcode::LD_DW_REG, 2, 6));
    const size_t Empty = Text.size();
    Text.push_back({});
    if (Mutation == 1)
      Text.push_back(encode(Opcode::ST_B_IMM, 6, 0, 8, 0));
    else if (Mutation == 2)
      Text.push_back(
          encode(Opcode::ST_DW_IMM, 6, 0, 88, kMaxProgramAccountDataSize + 1));
    else if (Mutation == 4)
      Text.push_back(encode(Opcode::ST_DW_IMM, 6, 0, 0, 0));
    const size_t LeafCall = Text.size();
    if (Mutation == 3)
      Text.push_back({});
    Text.push_back(encode(Opcode::LD_B_REG, 3, 6, 8));
    const size_t WrongMarker = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::LD_DW_REG, 3, 6, 88));
    const size_t LongData = Text.size();
    Text.push_back({});
    const size_t GoodLiteral = Literal(4, 0);
    const size_t Join = Text.size();
    Text.push_back({});
    const size_t BadLiteral = Literal(4, 0);
    const size_t CallX = Text.size();
    Text.push_back(encode(Opcode::CALL_REG, 4));
    const size_t Exit = Text.size();
    Text.push_back(encode(Opcode::EXIT));
    const size_t Good = Text.size();
    Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Bad = Text.size();
    Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
    Text.push_back(encode(Opcode::EXIT));
    if (Mutation == 3) {
      const size_t Leaf = Text.size();
      Text.push_back(encode(Opcode::MOV64_IMM, 0));
      Text.push_back(encode(Opcode::EXIT));
      Text[LeafCall] = encode(Opcode::CALL_IMM, 0, 1, 0, Leaf - LeafCall - 1);
    }
    Text[Empty] = encode(Opcode::JEQ64_IMM, 2, 0, Exit - Empty - 1, 0);
    Text[WrongMarker] =
        encode(Opcode::JNE64_IMM, 3, 0, BadLiteral - WrongMarker - 1, 255);
    Text[LongData] = encode(Opcode::JGT64_IMM, 3, 0, BadLiteral - LongData - 1,
                            kMaxProgramAccountDataSize);
    Text[Join] = encode(Opcode::JA, 0, 0, CallX - Join - 1);
    for (auto [Slot, Target] :
         {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
      const auto Encoded = test::loadImm64(4, kBytecodeStart + Target * 8);
      std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
    }
    auto Image = test::makeImage(Text, {});
    auto Program = analyze(Image);
    ASSERT_TRUE(static_cast<bool>(Program))
        << llvm::toString(Program.takeError());
    for (bool Contract : {false, true}) {
      auto Report = recoverCallXContexts(*Program, {Contract});
      ASSERT_TRUE(static_cast<bool>(Report))
          << llvm::toString(Report.takeError());
      bool SawGood = false, SawBad = false;
      bool SawSpecializedGood = false, SawSpecializedBad = false;
      for (const auto &Site : Report->Contexts) {
        if (!Site.IsRootContext || Site.EntryPrefixOnly ||
            Site.CallXSlot != CallX)
          continue;
        bool HasGood = Site.TargetSlot == Good;
        bool HasBad = Site.TargetSlot == Bad;
        for (const auto &Value : Site.TargetValueAlternatives.values()) {
          if (Value.ValueKind != RegisterValue::Kind::Constant)
            continue;
          HasGood |= Value.Value == kBytecodeStart + Good * kInstructionSize;
          HasBad |= Value.Value == kBytecodeStart + Bad * kInstructionSize;
        }
        SawGood |= HasGood;
        SawBad |= HasBad;
        if (!Site.GeneralizedInputs) {
          SawSpecializedGood |= HasGood;
          SawSpecializedBad |= HasBad;
        }
      }
      std::string Evidence =
          "contexts=" + std::to_string(Report->Contexts.size()) +
          " unresolved=" + std::to_string(Report->UnresolvedCallXSlots.size());
      for (const auto &Site : Report->Contexts) {
        Evidence +=
            " slot=" + std::to_string(Site.CallXSlot) + " target=" +
            (Site.TargetSlot ? std::to_string(*Site.TargetSlot) : "-") +
            " root=" + std::to_string(Site.IsRootContext) +
            " prefix=" + std::to_string(Site.EntryPrefixOnly) +
            " result=" + std::to_string(static_cast<unsigned>(Site.Result)) +
            " missing=" +
            std::to_string(static_cast<unsigned>(Site.Missing.Kind)) + " at=" +
            (Site.Missing.Slot ? std::to_string(*Site.Missing.Slot) : "-");
        for (const auto &Value : Site.TargetValueAlternatives.values())
          Evidence += " value=" + std::to_string(Value.Value);
        if (Evidence.size() > 500)
          break;
      }
      if (!GuestMutation)
        EXPECT_TRUE(SawGood) << Evidence;
      EXPECT_TRUE(SawBad) << Evidence;
      if (Contract && !InvalidatesMetadata) {
        EXPECT_TRUE(SawSpecializedGood) << Evidence;
        EXPECT_FALSE(SawSpecializedBad) << Evidence;
      }
      if (Contract && InvalidatesMetadata)
        EXPECT_TRUE(SawSpecializedBad) << Evidence;
    }
    std::vector<uint8_t> Input(10384);
    llvm::support::endian::write64le(Input.data(), 1);
    Input[8] = 255;
    auto Layout = validateSerializedInput(Input, AccountABI::V1);
    ASSERT_TRUE(static_cast<bool>(Layout))
        << llvm::toString(Layout.takeError());
    ExecutionEnvironment Environment;
    Environment.Memory.push_back({kInputStart, Input, true, "input"});
    auto Raw = executeRaw(*Program, std::move(Environment));
    ASSERT_TRUE(static_cast<bool>(Raw)) << llvm::toString(Raw.takeError());
    EXPECT_EQ(Raw->Status, ExecutionStatus::Returned) << Raw->Error;
    EXPECT_EQ(Raw->ReturnValue, GuestMutation ? 43u : 42u);
    std::vector<uint8_t> EmptyInput(48);
    auto EmptyLayout = validateSerializedInput(EmptyInput, AccountABI::V1);
    ASSERT_TRUE(static_cast<bool>(EmptyLayout))
        << llvm::toString(EmptyLayout.takeError());
    ExecutionEnvironment EmptyEnvironment;
    EmptyEnvironment.Memory.push_back({kInputStart, EmptyInput, true, "input"});
    auto EmptyRaw = executeRaw(*Program, std::move(EmptyEnvironment));
    ASSERT_TRUE(static_cast<bool>(EmptyRaw))
        << llvm::toString(EmptyRaw.takeError());
    EXPECT_EQ(EmptyRaw->Status, ExecutionStatus::Returned) << EmptyRaw->Error;
    EXPECT_EQ(EmptyRaw->ReturnValue, 0u);
  }
}

TEST(SBFCallXContexts, CheckedCurrentHeaderBooleanExcludesImpossibleTag) {
  for (bool MutateFlag : {false, true}) {
    std::vector<test::EncodedInstruction> Text;
    const auto Literal = [&](unsigned Register, uint64_t Value) {
      const size_t Slot = Text.size();
      const auto Encoded = test::loadImm64(Register, Value);
      Text.insert(Text.end(), Encoded.begin(), Encoded.end());
      return Slot;
    };
    Literal(6, kInputStart);
    Text.push_back(encode(Opcode::LD_DW_REG, 7, 6));
    const size_t Empty = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::MOV64_IMM, 9));
    Text.push_back(encode(Opcode::MOV64_IMM, 8, 0, 0, 8));
    Text.push_back(encode(Opcode::MOV64_REG, 3, 6));
    Text.push_back(encode(Opcode::ADD64_REG, 3, 8));
    Text.push_back(encode(Opcode::LD_B_REG, 4, 3));
    const size_t Original = Text.size();
    Text.push_back({});
    if (MutateFlag)
      Text.push_back(encode(Opcode::ST_B_IMM, 3, 0, 1, 2));
    Text.push_back(encode(Opcode::LD_B_REG, 4, 3, 1));
    const size_t WrongFlag = Text.size();
    Text.push_back({});
    const size_t GoodLiteral = Literal(5, 0);
    const size_t Join = Text.size();
    Text.push_back({});
    const size_t BadLiteral = Literal(5, 0);
    const size_t CallX = Text.size();
    Text.push_back(encode(Opcode::CALL_REG, 5));
    const size_t Exit = Text.size();
    Text.push_back(encode(Opcode::EXIT));
    const size_t Good = Text.size();
    Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Bad = Text.size();
    Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
    Text.push_back(encode(Opcode::EXIT));
    Text[Empty] = encode(Opcode::JEQ64_IMM, 7, 0, Exit - Empty - 1);
    Text[Original] = encode(Opcode::JNE64_IMM, 4, 0, Exit - Original - 1, 255);
    Text[WrongFlag] =
        encode(Opcode::JEQ64_IMM, 4, 0, BadLiteral - WrongFlag - 1, 2);
    Text[Join] = encode(Opcode::JA, 0, 0, CallX - Join - 1);
    for (auto [Slot, Target] :
         {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
      const auto Encoded = test::loadImm64(5, kBytecodeStart + Target * 8);
      std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
    }
    auto Program = analyze(test::makeImage(Text, {}));
    ASSERT_TRUE(static_cast<bool>(Program))
        << llvm::toString(Program.takeError());
    for (bool Contract : {false, true}) {
      auto Report = recoverCallXContexts(*Program, {Contract});
      ASSERT_TRUE(static_cast<bool>(Report))
          << llvm::toString(Report.takeError());
      bool SawGood = false, SawBad = false;
      for (const auto &Site : Report->Contexts) {
        if (!Site.IsRootContext || Site.EntryPrefixOnly ||
            Site.GeneralizedInputs || Site.CallXSlot != CallX)
          continue;
        SawGood |= Site.TargetSlot == Good;
        SawBad |= Site.TargetSlot == Bad;
        for (const auto &Value : Site.TargetValueAlternatives.values()) {
          if (Value.ValueKind != RegisterValue::Kind::Constant)
            continue;
          SawGood |= Value.Value == kBytecodeStart + Good * kInstructionSize;
          SawBad |= Value.Value == kBytecodeStart + Bad * kInstructionSize;
        }
      }
      if (!MutateFlag)
        EXPECT_TRUE(SawGood);
      EXPECT_EQ(SawBad, !Contract || MutateFlag);
    }
  }
}

TEST(SBFCallXContexts,
     CompleteMemoryReplayPreservesCheckedFactPastNonReturningCountLoop) {
  for (bool Ascending : {false, true}) {
    SCOPED_TRACE(Ascending);
    std::vector<test::EncodedInstruction> Text;
    const auto Literal = [&](unsigned Register, uint64_t Value) {
      const size_t Slot = Text.size();
      const auto Encoded = test::loadImm64(Register, Value);
      Text.insert(Text.end(), Encoded.begin(), Encoded.end());
      return Slot;
    };
    Text.push_back(encode(Opcode::MOV64_IMM, 6));
    for (int Offset : {-128, -120, -56, -48})
      Text.push_back(encode(Opcode::ST_DW_REG, 10, 6, Offset));
    std::vector<size_t> WarmCalls;
    for (size_t I = 0; I < kCallXContextSpecializationsPerEntry; ++I) {
      Text.push_back(encode(Opcode::MOV64_REG, 1, 10));
      Text.push_back(encode(Opcode::ADD64_IMM, 1, 0, 0, -128));
      Text.push_back(encode(Opcode::MOV64_REG, 2, 10));
      Text.push_back(encode(Opcode::ADD64_IMM, 2, 0, 0, -56));
      Text.push_back(encode(Opcode::MOV64_IMM, 3, 0, 0, I + 1));
      WarmCalls.push_back(Text.size());
      Text.push_back({});
    }
    Literal(6, kInputStart);
    Text.push_back(encode(Opcode::LD_DW_REG, 7, 6));
    const size_t Empty = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::MOV64_REG, 1, 10));
    Text.push_back(encode(Opcode::ADD64_IMM, 1, 0, 0, -128));
    Text.push_back(encode(Opcode::MOV64_REG, 2, 10));
    Text.push_back(encode(Opcode::ADD64_IMM, 2, 0, 0, -56));
    Text.push_back(encode(Opcode::MOV64_IMM, 3, 0, 0, 16));
    const size_t ReplayCall = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::LD_B_REG, 3, 6, 8));
    const size_t WrongMarker = Text.size();
    Text.push_back({});
    const size_t GoodLiteral = Literal(4, 0);
    const size_t Join = Text.size();
    Text.push_back({});
    const size_t BadLiteral = Literal(4, 0);
    const size_t CallX = Text.size();
    Text.push_back(encode(Opcode::CALL_REG, 4));
    const size_t EmptyReturn = Text.size();
    Text.push_back(encode(Opcode::EXIT));
    const size_t Good = Text.size();
    Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 42));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Bad = Text.size();
    Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 43));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Copy = Text.size();
    const size_t CopySyscall = Text.size();
    Text.push_back({});
    const size_t AbortBranch = Text.size();
    Text.push_back({});
    Text.push_back(encode(Opcode::LD_DW_REG, 4, 2));
    Text.push_back(encode(Opcode::ST_DW_REG, 1, 4));
    Text.push_back(encode(Opcode::LD_DW_REG, 4, 2, 8));
    Text.push_back(encode(Opcode::ST_DW_REG, 1, 4, 8));
    Text.push_back(encode(Opcode::MOV64_IMM, 5, 0, 0, Ascending ? 4 : 2));
    if (Ascending)
      Text.push_back(encode(Opcode::MOV64_IMM, 4));
    const size_t CountLoop = Text.size();
    if (Ascending) {
      Text.push_back(encode(Opcode::ADD64_IMM, 4, 0, 0, 1));
      Text.push_back(encode(Opcode::JGT64_REG, 5, 4,
                            static_cast<int>(CountLoop) -
                                static_cast<int>(Text.size()) - 1));
    } else {
      Text.push_back(encode(Opcode::SUB64_IMM, 5, 0, 0, 1));
      Text.push_back(encode(
          Opcode::JNE64_IMM, 5, 0,
          static_cast<int>(CountLoop) - static_cast<int>(Text.size()) - 1, 0));
    }
    Text.push_back(encode(Opcode::MOV64_IMM, 0));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Syscall = Text.size();
    Text.push_back(encode(Opcode::CALL_IMM, 0, 0, 0,
                          getSyscallInfo(Syscall::Memmove)->Hash));
    Text.push_back(encode(Opcode::EXIT));
    const size_t Abort = Text.size();
    Text.push_back(
        encode(Opcode::CALL_IMM, 0, 0, 0, findSyscallByName("abort")->Hash));
    Text.push_back(encode(Opcode::EXIT));
    Text[CopySyscall] =
        encode(Opcode::JNE64_IMM, 3, 0, Syscall - CopySyscall - 1, 16);
    Text[AbortBranch] =
        encode(Opcode::JEQ64_IMM, 5, 0, Abort - AbortBranch - 1, 0);
    for (size_t Slot : WarmCalls)
      Text[Slot] = encode(Opcode::CALL_IMM, 0, 1, 0, Copy - Slot - 1);
    Text[ReplayCall] = encode(Opcode::CALL_IMM, 0, 1, 0, Copy - ReplayCall - 1);
    Text[Empty] = encode(Opcode::JEQ64_IMM, 7, 0, EmptyReturn - Empty - 1, 0);
    Text[WrongMarker] =
        encode(Opcode::JNE64_IMM, 3, 0, BadLiteral - WrongMarker - 1, 255);
    Text[Join] = encode(Opcode::JA, 0, 0, CallX - Join - 1);
    for (auto [Slot, Target] :
         {std::pair{GoodLiteral, Good}, std::pair{BadLiteral, Bad}}) {
      const auto Encoded = test::loadImm64(4, kBytecodeStart + Target * 8);
      std::copy(Encoded.begin(), Encoded.end(), Text.begin() + Slot);
    }
    auto Program = analyze(test::makeImage(Text, {}));
    ASSERT_TRUE(static_cast<bool>(Program))
        << llvm::toString(Program.takeError());
    auto WithoutRuntimeContract = recoverCallXContexts(*Program, {true});
    ASSERT_TRUE(static_cast<bool>(WithoutRuntimeContract))
        << llvm::toString(WithoutRuntimeContract.takeError());
    EXPECT_FALSE(std::any_of(WithoutRuntimeContract->SummaryEdges.begin(),
                             WithoutRuntimeContract->SummaryEdges.end(),
                             [&](const auto &Edge) {
                               return Edge.CallerSlot == ReplayCall &&
                                      Edge.InstantiatedMemoryPathStores == 2;
                             }));
    auto Report = recoverCallXContexts(*Program, {true, false, true});
    ASSERT_TRUE(static_cast<bool>(Report))
        << llvm::toString(Report.takeError());
    EXPECT_TRUE(std::any_of(Report->SummaryEdges.begin(),
                            Report->SummaryEdges.end(), [&](const auto &Edge) {
                              return Edge.CallerSlot == ReplayCall &&
                                     Edge.InstantiatedMemoryPathStores == 2;
                            }));
    bool SawGood = false, SawBad = false;
    for (const auto &Site : Report->Contexts) {
      if (!Site.IsRootContext || Site.EntryPrefixOnly ||
          Site.GeneralizedInputs || Site.CallXSlot != CallX)
        continue;
      SawGood |= Site.TargetSlot == Good;
      SawBad |= Site.TargetSlot == Bad;
    }
    EXPECT_TRUE(SawGood);
    EXPECT_FALSE(SawBad);
  }
}

} // namespace
} // namespace neverd::sbf
