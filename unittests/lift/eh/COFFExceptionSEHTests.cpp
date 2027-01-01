//===- COFFExceptionSEHTests.cpp - SEH scope table tests --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "COFFExceptionTestsDetail.h"
#include "gtest/gtest.h"

#include "neverd/backend/llvm/WindowsEHNativeSource.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/loader/COFF/SEHGuardedRange.h"
#include "neverd/loader/ExceptionInfo.h"
#include "neverd/support/BinaryEncoding.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using namespace neverd;
using namespace neverd::coff_eh_test;

/// A function of 0x100 bytes at 0x1000 with \p Scopes.
ExceptionFunction withScopes(std::vector<SEHScopeRecord> Scopes) {
  ExceptionFunction F;
  F.CodeRange = {0x1000, 0x1100};
  F.SEH = SEHExceptionInfo{std::move(Scopes)};
  return F;
}

SEHScopeRecord filterScope(va_t Begin, va_t End, va_t Filter, va_t Handler) {
  return {{Begin, End}, SEHScopeKind::Filter, Filter, Handler, Handler};
}

/// Which record stands for the `__try` of each record, and the code the
/// `__try` guards.
using RecordTries = std::vector<std::tuple<size_t, va_t, va_t>>;
RecordTries recordTries(const ExceptionFunction &F, Arch TargetArch) {
  RecordTries Tries;
  for (const auto &Try : sehRecordTries(F, TargetArch))
    Tries.push_back(
        Try ? std::tuple(Try->First, Try->Range.Begin, Try->Range.End)
            : std::tuple(SIZE_MAX, va_t{0}, va_t{0}));
  return Tries;
}

/// Clang writes a record for each stretch of a `__try` that lies in the same
/// scopes, and until LLVM 20 each ended one byte past the return address of
/// its last call, where the next one begins.
TEST(SEHRecordTries, RecordsThatCrossAreOneTry) {
  SEHScopeRecord Finally{
      {0x1014, 0x1035}, SEHScopeKind::Finally, 0x2000, 0x2000, 0};
  EXPECT_EQ(
      recordTries(
          withScopes({Finally, filterScope(0x1014, 0x1035, 0x2040, 0x1040),
                      filterScope(0x1034, 0x1039, 0x2040, 0x1040)}),
          Arch::AArch64),
      (RecordTries{
          {0, 0x1014, 0x1038}, {1, 0x1014, 0x103C}, {1, 0x1014, 0x103C}}));
  // One meets the next, in any order.
  EXPECT_EQ(
      recordTries(withScopes({filterScope(0x1030, 0x1041, 0x2040, 0x1080),
                              filterScope(0x1010, 0x1021, 0x2040, 0x1080),
                              filterScope(0x1020, 0x1031, 0x2040, 0x1080)}),
                  Arch::X64),
      (RecordTries{
          {0, 0x1010, 0x1041}, {0, 0x1010, 0x1041}, {0, 0x1010, 0x1041}}));
}

TEST(SEHRecordTries, OtherRecordsStayApart) {
  // Another filter, or another handler block, is another `__try`.
  EXPECT_EQ(
      recordTries(withScopes({filterScope(0x1010, 0x1021, 0x2040, 0x1080),
                              filterScope(0x1020, 0x1031, 0x2060, 0x1080),
                              filterScope(0x1020, 0x1031, 0x2040, 0x1090)}),
                  Arch::X64),
      (RecordTries{
          {0, 0x1010, 0x1021}, {1, 0x1020, 0x1031}, {2, 0x1020, 0x1031}}));
  // One inside the other nests, and so does one over the same code: a filter
  // that declines is asked once for each.
  EXPECT_EQ(
      recordTries(withScopes({filterScope(0x1010, 0x1020, 0x2040, 0x1080),
                              filterScope(0x1010, 0x1020, 0x2040, 0x1080),
                              filterScope(0x1008, 0x1030, 0x2040, 0x1080)}),
                  Arch::X64),
      (RecordTries{
          {0, 0x1010, 0x1020}, {1, 0x1010, 0x1020}, {2, 0x1008, 0x1030}}));
  // A record whose range is not this function's code has no `__try`.
  EXPECT_EQ(
      recordTries(withScopes({filterScope(0x10F0, 0x1110, 0x2040, 0x1080),
                              filterScope(0x1010, 0x1020, 0x2040, 0x1080)}),
                  Arch::X64),
      (RecordTries{{SIZE_MAX, 0, 0}, {1, 0x1010, 0x1020}}));
}

/// The first of them takes every exception, so the others never see one.
TEST(SEHRecordTries, ACatchAllRepeatedOverItsRangeIsOneTry) {
  const SEHScopeRecord Takes{
      {0x1010, 0x1020}, SEHScopeKind::CatchAll, 0, 0x1080, 0x1080};
  SEHScopeRecord Elsewhere = Takes;
  Elsewhere.HandlerVA = Elsewhere.ContinuationVA = 0x1090;
  EXPECT_EQ(
      recordTries(withScopes({Takes, Takes, Elsewhere, Takes}), Arch::ARM),
      (RecordTries{{0, 0x1010, 0x1020},
                   {0, 0x1010, 0x1020},
                   {2, 0x1010, 0x1020},
                   {0, 0x1010, 0x1020}}));
}

TEST(ExceptionInfoIndex, ContinuationsRespectTheFirstRangeAndPrimaryEntries) {
  ExceptionInfo Info;
  const auto Add = [&](va_t Begin, va_t End, RuntimeFunctionKind Kind,
                       va_t Entry = 0) {
    ExceptionFunction F;
    F.CodeRange = {Begin, End};
    F.Kind = Kind;
    F.FunctionEntry = Entry;
    Info.Functions.push_back(F);
  };
  using Kind = RuntimeFunctionKind;
  Add(0x2200, 0x2220, Kind::Chained);
  Add(0x2100, 0x2110, Kind::Primary, 0x20f0);
  Add(0x2000, 0x2020, Kind::Fragment);
  Add(0x2000, 0x2010, Kind::Chained);
  Info.Functions.back().ParseStatus = ExceptionParseStatus::Malformed;
  Add(0x2300, 0x2310, Kind::Chained);
  Add(0x2300, 0x2320, Kind::Primary);
  Add(0x2400, 0x2400, Kind::Fragment);
  Add(0x2500, 0x2508, Kind::Fragment);
  Info.Functions.back().ParseStatus = ExceptionParseStatus::Partial;
  Info.rebuildIndex();
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x2000));
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x20f0));
  EXPECT_TRUE(Info.isFunctionContinuationAt(0x2100));
  EXPECT_TRUE(Info.isFunctionContinuationAt(0x2200));
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x2201));
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x2300));
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x2400));
  EXPECT_TRUE(Info.isFunctionContinuationAt(0x2500));
  // Language data can be resolved after the ranges have been indexed.
  Info.Functions.back().ParseStatus = ExceptionParseStatus::Malformed;
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x2500));
  Info.Functions.back().ParseStatus = ExceptionParseStatus::Complete;
  EXPECT_TRUE(Info.isFunctionContinuationAt(0x2500));
  // The range order is unchanged. The index must still pick up a change
  // to a record's role, entry or parse status.
  Info.Functions[0].Kind = Kind::Primary;
  Info.Functions[1].FunctionEntry = 0;
  Info.Functions[3].ParseStatus = ExceptionParseStatus::Complete;
  Info.rebuildIndex();
  EXPECT_TRUE(Info.isFunctionContinuationAt(0x2000));
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x2100));
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x2200));
  ExceptionInfo Manual;
  Manual.Functions = Info.Functions;
  Manual.FunctionIndex = Info.FunctionIndex;
  Manual.PrimaryFunctionEntries = Info.PrimaryFunctionEntries;
  EXPECT_TRUE(Manual.isFunctionContinuationAt(0x2000));
  EXPECT_FALSE(Manual.isFunctionContinuationAt(0x2300));
  Info.Functions.clear();
  Info.rebuildIndex();
  EXPECT_FALSE(Info.isFunctionContinuationAt(0x2000));
}

TEST(ExceptionInfoIndex, RebuildKeepsAnIndexInOrderAndPlacesChangedRanges) {
  ExceptionInfo Info;
  const auto Add = [&](va_t Begin, va_t End) {
    ExceptionFunction F;
    F.CodeRange = {Begin, End};
    Info.Functions.push_back(F);
  };
  Add(0x3000, 0x3010);
  Add(0x1000, 0x1020);
  Add(0x1000, 0x1010);
  Add(0x2000, 0x2010);
  Add(0x1000, 0x1010);
  // By start, then size, then position.
  Info.rebuildIndex();
  const std::vector<size_t> Ordered{2, 4, 1, 3, 0};
  EXPECT_EQ(Info.FunctionIndex, Ordered);
  EXPECT_EQ(Info.MaxCodeSize, 0x20u);
  Info.rebuildIndex();
  EXPECT_EQ(Info.FunctionIndex, Ordered);
  // A changed range and a new record are placed anew.
  Info.Functions[0].CodeRange = {0x0800, 0x0810};
  Info.rebuildIndex();
  EXPECT_EQ(Info.FunctionIndex, (std::vector<size_t>{0, 2, 4, 1, 3}));
  Add(0x2800, 0x2840);
  Info.rebuildIndex();
  EXPECT_EQ(Info.FunctionIndex, (std::vector<size_t>{0, 2, 4, 1, 3, 5}));
  EXPECT_EQ(Info.MaxCodeSize, 0x40u);
  EXPECT_EQ(Info.findFunction(0x2805), &Info.Functions[5]);
  // An index that lost its order is rebuilt.
  std::swap(Info.FunctionIndex[0], Info.FunctionIndex[5]);
  Info.rebuildIndex();
  EXPECT_EQ(Info.FunctionIndex, (std::vector<size_t>{0, 2, 4, 1, 3, 5}));
}

TEST(ExceptionInfoIndex, PrimaryEntriesAgreeForOrderedAndUnorderedRecords) {
  ExceptionInfo Info;
  const auto Add = [&](va_t Begin, RuntimeFunctionKind Kind,
                       ExceptionParseStatus Status) {
    ExceptionFunction F;
    F.CodeRange = {Begin, Begin + 0x10};
    F.Kind = Kind;
    F.ParseStatus = Status;
    Info.Functions.push_back(F);
  };
  Add(0x1000, RuntimeFunctionKind::Primary, ExceptionParseStatus::Complete);
  Add(0x1000, RuntimeFunctionKind::Primary, ExceptionParseStatus::Complete);
  Add(0x2000, RuntimeFunctionKind::Primary, ExceptionParseStatus::Malformed);
  Add(0x3000, RuntimeFunctionKind::Primary, ExceptionParseStatus::Complete);
  Add(0x4000, RuntimeFunctionKind::Primary, ExceptionParseStatus::Partial);
  const std::vector<va_t> Expected{0x1000, 0x3000, 0x4000};

  Info.rebuildIndex();
  EXPECT_EQ(Info.PrimaryFunctionEntries, Expected);
  std::swap(Info.Functions[3], Info.Functions[4]);
  Info.rebuildIndex();
  EXPECT_EQ(Info.PrimaryFunctionEntries, Expected);
  EXPECT_EQ(Info.findFunction(0x3008), &Info.Functions[4]);
}

TEST(COFFExceptionParser, EmptySEHTableMayEndAtTheMappedBoundary) {
  for (uint32_t Count : {0u, 1u}) {
    SCOPED_TRACE(Count);
    BinaryImage Img = makeX64ExceptionImage(sizeof(Count));
    addPersonalityImport(Img, Img.Base + 0x1100, "__C_specific_handler");
    writeLE<uint32_t>(Img.Segments[1].Data.data(), Count);
    ExceptionFunction F;
    F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1080};
    F.PersonalityVA = Img.Base + 0x1100;
    F.HandlerDataVA = Img.Base + 0x3000;
    Img.ExceptionMetadata.Functions.push_back(std::move(F));
    coff_loader::resolveExceptionHandlers(Img);
    const auto &Decoded = Img.ExceptionMetadata.Functions.front();
    EXPECT_EQ(Decoded.ParseStatus, Count ? ExceptionParseStatus::Malformed
                                         : ExceptionParseStatus::Complete);
    EXPECT_EQ(bool(Decoded.SEH), Count == 0);
    if (Decoded.SEH)
      EXPECT_TRUE(Decoded.SEH->Scopes.empty());
  }
}

TEST(COFFExceptionParser, LoadOnlyFunctionEntriesSkipsUnrelatedLanguageTables) {
  BinaryImage Img = makeX64ExceptionImage(0x40);
  addPersonalityImport(Img, Img.Base + 0x11f0, "__C_specific_handler");
  uint8_t *X = Img.Segments[1].Data.data();
  writeLE<uint32_t>(X, 1);
  writeLE<uint32_t>(X + 4, 0x1000);
  writeLE<uint32_t>(X + 8, 0x1040);
  writeLE<uint32_t>(X + 12, 1);
  writeLE<uint32_t>(X + 16, 0x1080);
  writeLE<uint32_t>(X + 20, 1);
  writeLE<uint32_t>(X + 24, 0x1100);
  writeLE<uint32_t>(X + 28, 0x1140);
  writeLE<uint32_t>(X + 32, 1);
  writeLE<uint32_t>(X + 36, 0x1180);

  ExceptionFunction First;
  First.CodeRange = {Img.Base + 0x1000, Img.Base + 0x10c0};
  First.PersonalityVA = Img.Base + 0x11f0;
  First.HandlerDataVA = Img.Base + 0x3000;
  ExceptionFunction Second;
  Second.CodeRange = {Img.Base + 0x1100, Img.Base + 0x11c0};
  Second.PersonalityVA = Img.Base + 0x11f0;
  Second.HandlerDataVA = Img.Base + 0x3014;
  Img.ExceptionMetadata.Functions.push_back(std::move(First));
  Img.ExceptionMetadata.Functions.push_back(std::move(Second));
  Img.LoadOnlyFunctionEntries.insert(Img.Base + 0x1000);

  coff_loader::resolveExceptionHandlers(Img);
  ASSERT_EQ(Img.ExceptionMetadata.Functions.size(), 2u);
  EXPECT_TRUE(Img.ExceptionMetadata.Functions[0].SEH.has_value());
  EXPECT_TRUE(Img.ExceptionMetadata.Functions[0].LanguageTablesResolved);
  EXPECT_FALSE(Img.ExceptionMetadata.Functions[1].SEH.has_value());
  EXPECT_FALSE(Img.ExceptionMetadata.Functions[1].LanguageTablesResolved);

  coff_loader::ensureExceptionHandlers(Img, {Img.Base + 0x1100});
  ASSERT_TRUE(Img.ExceptionMetadata.Functions[1].SEH.has_value());
  EXPECT_EQ(Img.ExceptionMetadata.Functions[1].SEH->Scopes.size(), 1u);
  EXPECT_EQ(Img.ExceptionMetadata.Functions[1].SEH->Scopes[0].HandlerVA,
            Img.Base + 0x1180);
}

TEST(COFFExceptionParser, FramesSharingAHandlerNameKeepSeparateDecodeStatus) {
  BinaryImage Img = makeX64ExceptionImage(8);
  const va_t Handler = Img.Base + 0x11f0;
  // An empty table and a truncated one use the same personality.
  uint8_t *X = Img.Segments[1].Data.data();
  writeLE<uint32_t>(X, 0);
  writeLE<uint32_t>(X + 4, 1);
  for (unsigned I : {0u, 1u}) {
    ExceptionFunction F;
    const va_t Begin = Img.Base + 0x1000 + I * 0x80;
    F.CodeRange = {Begin, Begin + 0x80};
    F.Encoding = ExceptionEncoding::X64UnwindV1;
    F.PersonalityVA = Handler;
    F.HandlerDataVA = Img.Base + 0x3000 + I * 4;
    Img.ExceptionMetadata.Functions.push_back(std::move(F));
  }
  coff_loader::resolveExceptionHandlers(Img);
  const auto &Frames = Img.ExceptionMetadata.Functions;
  for (const auto &F : Frames)
    ASSERT_EQ(F.Personality, ExceptionPersonality::Unknown);

  addPersonalityImport(Img, Handler, "__C_specific_handler");
  coff_loader::refreshExceptionHandlerNames(Img);
  ASSERT_EQ(Frames.size(), 2u);
  for (const auto &F : Frames) {
    EXPECT_EQ(F.Personality, ExceptionPersonality::CSpecificHandler);
    EXPECT_EQ(F.PersonalityName, "__C_specific_handler");
    EXPECT_TRUE(F.LanguageTablesResolved);
  }
  EXPECT_EQ(Frames[0].ParseStatus, ExceptionParseStatus::Complete);
  ASSERT_TRUE(Frames[0].SEH.has_value());
  EXPECT_TRUE(Frames[0].SEH->Scopes.empty());
  EXPECT_EQ(Frames[1].ParseStatus, ExceptionParseStatus::Malformed);
  EXPECT_FALSE(Frames[1].SEH.has_value());
}

TEST(COFFExceptionParser, ASelectedFrameStillDecodesAnAlreadyLoadedFilter) {
  BinaryImage Img = makeX64ExceptionImage();
  addPersonalityImport(Img, Img.Base + 0x11f0, "__C_specific_handler");
  // The filter's empty scope table precedes the parent's single record.
  uint8_t *X = Img.Segments[1].Data.data();
  writeLE<uint32_t>(X, 0);
  writeLE<uint32_t>(X + 4, 1);
  writeLE<uint32_t>(X + 8, 0x1100);
  writeLE<uint32_t>(X + 12, 0x1140);
  writeLE<uint32_t>(X + 16, 0x1000);
  writeLE<uint32_t>(X + 20, 0x1180);

  ExceptionFunction Filter;
  Filter.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1040};
  Filter.PersonalityVA = Img.Base + 0x11f0;
  Filter.HandlerDataVA = Img.Base + 0x3000;
  ExceptionFunction Parent;
  Parent.CodeRange = {Img.Base + 0x1100, Img.Base + 0x11c0};
  Parent.PersonalityVA = Img.Base + 0x11f0;
  Parent.HandlerDataVA = Img.Base + 0x3004;
  auto &Functions = Img.ExceptionMetadata.Functions;
  Functions.push_back(std::move(Filter));
  Functions.push_back(std::move(Parent));

  // The filter was passed over before its parent selected it. Nothing
  // has to be loaded, but a second pass still has to decode it.
  ASSERT_TRUE(Img.COFFPDataRecords.empty());
  coff_loader::ensureExceptionHandlers(Img, {Img.Base + 0x1100});
  ASSERT_EQ(Functions.size(), 2u);
  ASSERT_TRUE(Functions[1].SEH.has_value());
  ASSERT_EQ(Functions[1].SEH->Scopes.size(), 1u);
  EXPECT_EQ(Functions[1].SEH->Scopes[0].FilterOrFinallyVA, Img.Base + 0x1000);
  ASSERT_TRUE(Functions[0].SEH.has_value());
  EXPECT_TRUE(Functions[0].SEH->Scopes.empty());
  EXPECT_TRUE(Functions[0].LanguageTablesResolved);
}

TEST(COFFExceptionParser, ReconstructsCSpecificScopeTable) {
  BinaryImage Img = makeX64ExceptionImage(0x200);
  addPersonalityImport(Img, Img.Base + 0x1100, "__C_specific_handler");
  uint8_t *X = Img.Segments[1].Data.data();
  writeLE<uint32_t>(X, 1);
  writeLE<uint32_t>(X + 4, 0x1000);
  writeLE<uint32_t>(X + 8, 0x1040);
  writeLE<uint32_t>(X + 12, 1); // catch-all filter
  writeLE<uint32_t>(X + 16, 0x1080);

  ExceptionFunction F;
  F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1200};
  F.PersonalityVA = Img.Base + 0x1100;
  F.HandlerDataVA = Img.Base + 0x3000;
  F.Personality = ExceptionPersonality::Unknown;
  Img.ExceptionMetadata.Functions.push_back(std::move(F));

  coff_loader::resolveExceptionHandlers(Img);
  const ExceptionFunction &Decoded = Img.ExceptionMetadata.Functions[0];
  EXPECT_EQ(Decoded.PersonalityVA, Img.Base + 0x1100);
  EXPECT_EQ(Decoded.Personality, ExceptionPersonality::CSpecificHandler);
  ASSERT_TRUE(Decoded.SEH.has_value());
  ASSERT_EQ(Decoded.SEH->Scopes.size(), 1u);
  EXPECT_EQ(Decoded.SEH->Scopes[0].Kind, SEHScopeKind::CatchAll);
  EXPECT_EQ(Decoded.SEH->Scopes[0].GuardedRange.Begin, Img.Base + 0x1000);
  EXPECT_EQ(Decoded.SEH->Scopes[0].HandlerVA, Img.Base + 0x1080);
}

TEST(COFFExceptionParser, AnEmptyFinallyNamesCodeWithoutAddingAnActiveRange) {
  auto Img = makeX64ExceptionImage();
  addPersonalityImport(Img, Img.Base + 0x1100, "__C_specific_handler");
  uint8_t *X = Img.Segments[1].Data.data();
  writeLE<uint32_t>(X, 3);
  auto Row = [&](unsigned I, uint32_t Begin, uint32_t End, uint32_t Handler,
                 uint32_t Jump) {
    auto *P = X + 4 + 16 * I;
    writeLE<uint32_t>(P, Begin);
    writeLE<uint32_t>(P + 4, End);
    writeLE<uint32_t>(P + 8, Handler);
    writeLE<uint32_t>(P + 12, Jump);
  };
  Row(0, 0x1010, 0x1020, 0x1140, 0);
  Row(1, 0x1020, 0x1020, 0x1150, 0);
  Row(2, 0x1030, 0x1030, 0x1160, 0x1040);
  ExceptionFunction F;
  F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1080};
  F.Encoding = ExceptionEncoding::X64UnwindV1;
  F.PersonalityVA = Img.Base + 0x1100;
  F.HandlerDataVA = Img.Base + 0x3000;
  Img.ExceptionMetadata.Functions.push_back(std::move(F));
  coff_loader::resolveExceptionHandlers(Img);
  const auto &Parent = Img.ExceptionMetadata.Functions.front();
  ASSERT_EQ(Parent.ParseStatus, ExceptionParseStatus::Complete);
  ASSERT_TRUE(Parent.SEH);
  ASSERT_EQ(Parent.SEH->Scopes.size(), 1u);
  EXPECT_EQ(Parent.SEH->Scopes.front().FilterOrFinallyVA, Img.Base + 0x1140);
  const auto Names = [&](va_t RVA) {
    return coff_loader::isEmptySEHFinally(Img, Parent, Img.Base + RVA);
  };
  EXPECT_FALSE(Names(0x1140));
  EXPECT_TRUE(Names(0x1150));
  EXPECT_FALSE(Names(0x1160));
  Img.BytePatchRanges.emplace_back(Parent.HandlerDataVA, 4);
  EXPECT_FALSE(Names(0x1150));
  Img.BytePatchRanges.clear();
  // A different active scope with the same count is a different table.
  Row(0, 0x1010, 0x1020, 0x1180, 0);
  EXPECT_FALSE(Names(0x1150));
  Row(0, 0x1010, 0x1020, 0x1140, 0);
  // A collapsed scope from another function or a malformed neighboring
  // record cannot establish the owner of this callback.
  Row(1, 0x1080, 0x1080, 0x1150, 0);
  EXPECT_FALSE(Names(0x1150));
  Row(1, 0x1020, 0x1020, 0x1150, 0);
  Row(2, 0x1030, 0x1030, 0, 0);
  EXPECT_FALSE(Names(0x1150));
}

TEST(COFFExceptionParser, MarksFunctionPartialForEmptySEHScope) {
  BinaryImage Img = makeX64ExceptionImage(0x200);
  addPersonalityImport(Img, Img.Base + 0x1100, "__C_specific_handler");
  uint8_t *X = Img.Segments[1].Data.data();
  writeLE<uint32_t>(X, 1);
  writeLE<uint32_t>(X + 4, 0x1020);
  writeLE<uint32_t>(X + 8, 0x1020);
  writeLE<uint32_t>(X + 12, 1); // catch-all filter
  writeLE<uint32_t>(X + 16, 0x1080);

  ExceptionFunction F;
  F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1200};
  F.Encoding = ExceptionEncoding::X64UnwindV1;
  F.PersonalityVA = Img.Base + 0x1100;
  F.HandlerDataVA = Img.Base + 0x3000;
  Img.ExceptionMetadata.Functions.push_back(std::move(F));

  coff_loader::resolveExceptionHandlers(Img);
  const ExceptionFunction &Decoded = Img.ExceptionMetadata.Functions[0];
  EXPECT_EQ(Decoded.ParseStatus, ExceptionParseStatus::Partial);
  EXPECT_FALSE(Decoded.canRegenerateLanguageMetadata());
  ASSERT_TRUE(Decoded.SEH.has_value());
  ASSERT_EQ(Decoded.SEH->Scopes.size(), 1u);
  EXPECT_EQ(Decoded.SEH->Scopes[0].ParseStatus, ExceptionParseStatus::Partial);
  EXPECT_EQ(Decoded.SEH->Scopes[0].GuardedRange.Begin, Img.Base + 0x1020);
  EXPECT_EQ(Decoded.SEH->Scopes[0].GuardedRange.End, Img.Base + 0x1020);
}

TEST(COFFExceptionParser, ResolvesAArch64PersonalityBranchVeneer) {
  BinaryImage Img = makeX64ExceptionImage();
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  uint8_t *Text = Img.Segments[0].Data.data();
  writeLE<uint32_t>(Text + 0x100, 0x14000008); // b +0x20

  Symbol Personality;
  Personality.Name = "__C_specific_handler";
  Personality.Addr = Img.Base + 0x1120;
  Personality.IsFunc = true;
  Img.Symbols.push_back(std::move(Personality));
  writeLE<uint32_t>(Img.Segments[1].Data.data(), 0); // empty scope table

  ExceptionFunction F;
  F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1080};
  F.PersonalityVA = Img.Base + 0x1100;
  F.HandlerDataVA = Img.Base + 0x3000;
  Img.ExceptionMetadata.Functions.push_back(std::move(F));

  coff_loader::resolveExceptionHandlers(Img);
  const ExceptionFunction &Decoded = Img.ExceptionMetadata.Functions[0];
  EXPECT_EQ(Decoded.Personality, ExceptionPersonality::CSpecificHandler);
  EXPECT_EQ(Decoded.PersonalityName, "__C_specific_handler");
  EXPECT_EQ(Decoded.ParseStatus, ExceptionParseStatus::Complete);
  ASSERT_TRUE(Decoded.SEH.has_value());
  EXPECT_TRUE(Decoded.SEH->Scopes.empty());
}

TEST(COFFExceptionParser, ResolvesThumbPersonalityImportThunk) {
  // A focused load's discovery has recorded no stub here: the thunk's own bytes
  // name the import's slot, 0x40402C below.
  BinaryImage Img = makeX64ExceptionImage();
  Img.Arch = Arch::ARM;
  Img.Bits = Bitness::Bits32;
  Img.Mode = InstructionMode::Thumb;
  Img.Base = 0x400000;
  Img.Segments[0].VA = Img.Base + 0x1000;
  Img.Segments[1].VA = Img.Base + 0x3000;
  uint8_t *Text = Img.Segments[0].Data.data();
  // movw ip, #0x402c; movt ip, #0x40; ldr.w pc, [ip]
  const uint16_t Thunk[] = {0xf244, 0x0c2c, 0xf2c0, 0x0c40, 0xf8dc, 0xf000};
  for (size_t I = 0; I < std::size(Thunk); ++I)
    writeLE<uint16_t>(Text + 0x100 + I * 2, Thunk[I]);
  Import Imp;
  Imp.Module = "vcruntime-test.dll";
  Imp.Name = "__C_specific_handler";
  Imp.IATAddr = 0x40402c;
  Img.Imports.push_back(std::move(Imp));
  writeLE<uint32_t>(Img.Segments[1].Data.data(), 0); // empty scope table

  ExceptionFunction F;
  F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1080};
  F.PersonalityVA = Img.Base + 0x1101;
  F.HandlerDataVA = Img.Base + 0x3000;
  Img.ExceptionMetadata.Functions.push_back(std::move(F));

  coff_loader::resolveExceptionHandlers(Img);
  const ExceptionFunction &Decoded = Img.ExceptionMetadata.Functions[0];
  EXPECT_EQ(Decoded.Personality, ExceptionPersonality::CSpecificHandler);
  EXPECT_EQ(Decoded.PersonalityName, "__C_specific_handler");
  EXPECT_EQ(Decoded.ParseStatus, ExceptionParseStatus::Complete);

  // The same bytes reading through another register are no such thunk.
  BinaryImage Other = Img;
  writeLE<uint16_t>(Other.Segments[0].Data.data() + 0x100 + 8, 0xf8dd);
  Other.ExceptionMetadata.Functions[0] = ExceptionFunction();
  Other.ExceptionMetadata.Functions[0].CodeRange = {Other.Base + 0x1000,
                                                    Other.Base + 0x1080};
  Other.ExceptionMetadata.Functions[0].PersonalityVA = Other.Base + 0x1101;
  Other.ExceptionMetadata.Functions[0].HandlerDataVA = Other.Base + 0x3000;
  coff_loader::resolveExceptionHandlers(Other);
  EXPECT_EQ(Other.ExceptionMetadata.Functions[0].Personality,
            ExceptionPersonality::Unknown);
}

TEST(COFFExceptionParser, NormalizesOnlyExactAArch64ConstantTrueFilterThunks) {
  constexpr uint32_t Prologue[] = {
      0xa9bf7bfdu, // stp x29, x30, [sp, #-16]!
      0xaa0103fdu, // mov x29, x1
      0x52800020u, // mov w0, #1
      0xa8c17bfdu, // ldp x29, x30, [sp], #16
      0xd65f03c0u, // ret
  };
  constexpr uint32_t Leaf[] = {
      0x52800020u, // mov w0, #1
      0xd65f03c0u, // ret
  };

  auto Decode = [&](Arch TargetArch, llvm::ArrayRef<uint32_t> FilterCode) {
    BinaryImage Img = makeX64ExceptionImage(0x200);
    Img.Arch = TargetArch;
    Img.Bits = Bitness::Bits64;
    addPersonalityImport(Img, Img.Base + 0x1100, "__C_specific_handler");

    uint8_t *Text = Img.Segments[0].Data.data();
    for (size_t I = 0; I < FilterCode.size(); ++I)
      writeLE<uint32_t>(Text + 0x90 + I * sizeof(uint32_t), FilterCode[I]);
    uint8_t *XData = Img.Segments[1].Data.data();
    writeLE<uint32_t>(XData, 1);
    writeLE<uint32_t>(XData + 4, 0x1000);
    writeLE<uint32_t>(XData + 8, 0x1040);
    writeLE<uint32_t>(XData + 12, 0x1090);
    writeLE<uint32_t>(XData + 16, 0x1060);

    ExceptionFunction F;
    F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1080};
    F.Encoding = TargetArch == Arch::AArch64 ? ExceptionEncoding::ARM64Unpacked
                                             : ExceptionEncoding::X64UnwindV1;
    F.PersonalityVA = Img.Base + 0x1100;
    F.HandlerDataVA = Img.Base + 0x3000;
    Img.ExceptionMetadata.Functions.push_back(std::move(F));
    coff_loader::resolveExceptionHandlers(Img);
    return Img;
  };

  for (llvm::ArrayRef<uint32_t> FilterCode :
       {llvm::ArrayRef<uint32_t>(Prologue), llvm::ArrayRef<uint32_t>(Leaf)}) {
    BinaryImage Img = Decode(Arch::AArch64, FilterCode);
    const ExceptionFunction &Decoded = Img.ExceptionMetadata.Functions.front();
    ASSERT_TRUE(Decoded.SEH.has_value());
    ASSERT_EQ(Decoded.SEH->Scopes.size(), 1u);
    EXPECT_EQ(Decoded.SEH->Scopes.front().Kind, SEHScopeKind::CatchAll);
    EXPECT_EQ(Decoded.SEH->Scopes.front().FilterOrFinallyVA, 0u);
    EXPECT_EQ(Decoded.SEH->Scopes.front().NormalizedFilterVA,
              Img.Base + 0x1090);
    EXPECT_FALSE(Decoded.canRegenerateLanguageMetadata());

    const WindowsEHNativeSourceClassification IRSource =
        classifyWindowsEHNativeSource(Decoded, Arch::AArch64,
                                      BinaryFormat::COFF,
                                      WindowsEHNativeCapability::IRLowering);
    EXPECT_TRUE(IRSource.canLowerNativeIR());
    const WindowsEHNativeSourceClassification PatchSource =
        classifyWindowsEHNativeSource(Decoded, Arch::AArch64,
                                      BinaryFormat::COFF,
                                      WindowsEHNativeCapability::OutputPatch);
    EXPECT_FALSE(PatchSource.canPatchOutput());
    EXPECT_EQ(PatchSource.Reason,
              WindowsEHNativeSourceReason::UnsupportedSEHCallbackABI);
  }

  std::array<uint32_t, 5> ReturnsFalse;
  std::copy(std::begin(Prologue), std::end(Prologue), ReturnsFalse.begin());
  ReturnsFalse[2] = 0x52800000u; // mov w0, #0
  for (auto [TargetArch, FilterCode] :
       {std::pair{Arch::AArch64, llvm::ArrayRef<uint32_t>(ReturnsFalse)},
        std::pair{Arch::X64, llvm::ArrayRef<uint32_t>(Prologue)}}) {
    BinaryImage Img = Decode(TargetArch, FilterCode);
    const ExceptionFunction &Decoded = Img.ExceptionMetadata.Functions.front();
    ASSERT_TRUE(Decoded.SEH.has_value());
    ASSERT_EQ(Decoded.SEH->Scopes.size(), 1u);
    EXPECT_EQ(Decoded.SEH->Scopes.front().Kind, SEHScopeKind::Filter);
    EXPECT_EQ(Decoded.SEH->Scopes.front().FilterOrFinallyVA, Img.Base + 0x1090);
    EXPECT_EQ(Decoded.SEH->Scopes.front().NormalizedFilterVA, 0u);
  }
}

TEST(COFFExceptionParser, DoesNotTreatAArch64CallAsBranchVeneer) {
  BinaryImage Img = makeX64ExceptionImage();
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  writeLE<uint32_t>(Img.Segments[0].Data.data() + 0x100,
                    0x94000008); // bl +0x20

  Symbol Personality;
  Personality.Name = "__C_specific_handler";
  Personality.Addr = Img.Base + 0x1120;
  Personality.IsFunc = true;
  Img.Symbols.push_back(std::move(Personality));
  // Language data the unresolved personality leaves uninterpreted, which is
  // what keeps the record short of complete.
  writeLE<uint32_t>(Img.Segments[1].Data.data(), 1);

  ExceptionFunction F;
  F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1080};
  F.PersonalityVA = Img.Base + 0x1100;
  F.HandlerDataVA = Img.Base + 0x3000;
  Img.ExceptionMetadata.Functions.push_back(std::move(F));

  coff_loader::resolveExceptionHandlers(Img);
  const ExceptionFunction &Decoded = Img.ExceptionMetadata.Functions[0];
  EXPECT_EQ(Decoded.Personality, ExceptionPersonality::Unknown);
  EXPECT_EQ(Decoded.ParseStatus, ExceptionParseStatus::Partial);
  EXPECT_FALSE(Decoded.SEH.has_value());
}

} // namespace
