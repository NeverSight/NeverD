//===- BTFTypeImportTests.cpp - Local kernel type graphs
//-------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/types/BTFTypeImport.h"
#include "neverd/types/LocalTypes.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

using namespace neverd::types;

namespace {
constexpr char Names[] =
    "\0int\0node\0next\0flags\0count\0code\0big\0callback\0signed char";

std::vector<uint8_t> section(std::initializer_list<uint32_t> Words) {
  const uint32_t N = Words.size() * 4;
  std::vector<uint8_t> Buf(24 + N);
  auto Write = [&](size_t At, uint32_t X) {
    llvm::support::endian::write32le(Buf.data() + At, X);
  };
  Write(0, 0x1eb9f);
  Write(4, 24);
  Write(12, N);
  Write(16, N);
  Write(20, sizeof(Names));
  size_t At = 24;
  for (uint32_t W : Words) {
    Write(At, W);
    At += 4;
  }
  Buf.insert(Buf.end(), std::begin(Names), std::end(Names));
  return Buf;
}
} // namespace

TEST(BTFTypeImport, ForwardEdgesAnonymousUnionBitfieldsAndWideEnumerators) {
  auto Data = section({1,          0x01000000, 4,          0x01000020, // 1 int
                       0,          0x02000000, 3, // 2 pointer to the later node
                       5,          0x84000003, 16, // 3 struct node
                       10,         2,          0,          15,
                       1,          0x03000043, 0,          4,
                       96,         0,          0x05000001, 4,
                       21,         1,          0, // 4 anonymous union
                       27,         0x13000001, 8,          32,
                       7,          3, // 5 unsigned enum64
                       0,          0x0d000002, 1,          10,
                       2,          0,          0, // 6 int (node *, ...)
                       0,          0x02000000, 6,          36,
                       0x08000000, 7});
  Data.insert(Data.begin(), 33, 0x41);
  TypeLibrary L(DataModel::LP64);
  auto Stats = importBTFTypes(Data, L, true);
  ASSERT_TRUE(static_cast<bool>(Stats)) << llvm::toString(Stats.takeError());
  EXPECT_EQ(Stats->Structs, 1u);
  ASSERT_NE(L.find("node"), nullptr);
  const auto &N = *L.find("node");
  EXPECT_EQ(N.Origin, TypeOrigin::BTF);
  ASSERT_EQ(N.Record->Members.size(), 3u);
  const auto &M = N.Record->Members;
  EXPECT_EQ(M[0].Type->Element->Name, "node");
  EXPECT_EQ(M[0].Type->PointerBytes, 8u);
  EXPECT_EQ(M[1].BitWidth, 3u);
  EXPECT_EQ(M[1].BitOffset, 67u);
  EXPECT_EQ(M[1].StorageBitOffset, 64u);
  ASSERT_TRUE(M[2].isAnonymous());
  EXPECT_TRUE(M[2].Type->Record->Union);
  EXPECT_EQ(M[2].Type->Record->Members.front().Name, "count");
  ASSERT_NE(L.find("code"), nullptr);
  EXPECT_EQ(L.find("code")->Enum->Values.front().Value, 0x300000007ULL);
  ASSERT_NE(L.find("callback"), nullptr);
  auto F = L.find("callback")->Target->Element->Function;
  ASSERT_TRUE(F);
  EXPECT_TRUE(F->Variadic);
  ASSERT_EQ(F->Params.size(), 1u);
  EXPECT_EQ(F->Params.front().Type->Element->Name, "node");
}

TEST(BTFTypeImport, SameSpellingDoesNotRedirectPointersAcrossUnits) {
  auto Data = section({5, 0x04000000, 8, 5, 0x04000000, 12, 0, 0x02000000, 2,
                       36, 0x08000000, 3});
  TypeLibrary L(DataModel::ILP32);
  auto Stats = importBTFTypes(Data, L, false);
  ASSERT_TRUE(static_cast<bool>(Stats)) << llvm::toString(Stats.takeError());
  EXPECT_EQ(Stats->Conflicts.size(), 1u);
  EXPECT_EQ(L.find("node")->Record->Size, 8u);
  const auto Ref = L.find("callback")->Target;
  EXPECT_EQ(Ref->PointerBytes, 4u);
  EXPECT_EQ(L.find(Ref->Element->Name)->Record->Size, 12u);
}

TEST(BTFTypeImport, RecordAndEnumSharingATagKeepTheirOwnIdentities) {
  auto Data = section(
      {5, 0x06000001, 4, 32, 7, 5, 0x04000001, 4, 15, 1, 0, 5, 0x08000000, 2});
  TypeLibrary L(DataModel::LP64);
  auto Stats = importBTFTypes(Data, L, false);
  ASSERT_TRUE(static_cast<bool>(Stats)) << llvm::toString(Stats.takeError());
  ASSERT_NE(L.find("node"), nullptr);
  const auto &N = *L.find("node");
  ASSERT_TRUE(N.Record);
  EXPECT_TRUE(N.TypedefNamed);
  ASSERT_EQ(N.Record->Members.size(), 1u);
  auto *E = L.find(N.Record->Members.front().Type->Name);
  ASSERT_NE(E, nullptr);
  ASSERT_TRUE(E->Enum);
  EXPECT_EQ(E->Enum->Values.front().Value, 7u);
}

TEST(BTFTypeImport, InvalidOrAmbiguousInputPublishesNothing) {
  auto Good = section({5, 0x04000000, 8});
  auto Reject = [](const auto &Data, bool Flat = false) {
    TypeLibrary L(DataModel::LP64);
    auto Stats = importBTFTypes(Data, L, Flat);
    EXPECT_FALSE(static_cast<bool>(Stats));
    if (!Stats)
      llvm::consumeError(Stats.takeError());
    EXPECT_EQ(L.size(), 0u);
  };
  auto Two = Good;
  Two.insert(Two.end(), Good.begin(), Good.end());
  Reject(Two, true);
  Good.pop_back();
  Reject(Good);
  Reject(section({5, 0x04000000, 8, 5, 0x04000001, 8, 10, 99, 0}));
  Reject(section({5, 0x04000001, 8, 10, 1, 128}));
  Reject(section({5, 0x04000001, 8, 10, 2, 0, 0, 0x02000000, 2}));
  Reject(section({5, 0x04000000, 8, 0xffffffff, 0x04000000, 8}));
  Reject(section({1, 0x01000000, 4, 0x01000020, 5, 0x04000001, 8, 10, 1,
                  56})); // field extends past end
  Reject(section({5, 0x0400ffff, 0}));
  Reject(section({0, 0x3f000000, 0}));
}

TEST(BTFTypeImport, SingleIntegerWrapperRequiresTheEntireCarrier) {
  // An integer page-table entry is frequently wrapped in an anonymous
  // struct. Do not extend the integer ABI to padded records or bitfields.
  for (uint32_t PointerBytes : {4u, 8u})
    for (uint32_t Size : {4u, 8u})
      for (uint32_t Info : {0x04000001u, 0x84000001u, 0x05000001u}) {
        const auto Data = section({
            1,  0x01000000, 4,    0x01000020,       // 1 int
            0,  Info,       Size, 0,          1, 0, // 2 record
            5,  0x08000000, 2,                      // 3 typedef
            0,  0x0d000001, 0,    0,          3,    // 4 void(typedef)
            10, 0x0c000001, 4,
        });
        bool Seen = false;
        auto Error = visitBTFIntegerFunctions(
            Data, PointerBytes,
            [&](llvm::StringRef, llvm::ArrayRef<uint16_t> Widths, bool) {
              Seen = true;
              EXPECT_EQ(Widths.vec(), (std::vector<uint16_t>{4}));
            });
        ASSERT_FALSE(Error) << llvm::toString(std::move(Error));
        EXPECT_EQ(Seen, PointerBytes == 8 && Size == 4 && Info == 0x04000001);
      }
}

TEST(BTFTypeImport, EmptyDefinitionAndVariadicMarkerAreDistinct) {
  for (uint32_t Result : {0u, 1u}) {
    auto Data = section({
        1,  0x01000000, 4,      0x01000020,    // 1 int
        0,  0x0d000000, Result,                // 2 fixed, no arguments
        0,  0x0d000001, Result, 0,          0, // 3 ellipsis
        27, 0x0c000001, 2,                     // 4 code
        21, 0x0c000001, 3,                     // 5 count
        5,  0x0c000002, 2,                     // 6 external
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    auto D = btfScalarDefinition(**Index, "code", 8);
    ASSERT_TRUE(D);
    EXPECT_TRUE(D->Parameters.empty());
    EXPECT_EQ(D->Result.Bytes, Result ? 4 : 0);
    EXPECT_FALSE(btfScalarDefinition(**Index, "count", 8));
    EXPECT_FALSE(btfScalarDefinition(**Index, "node", 8));
    uint32_t Code = 0, Count = 0, External = 0;
    EXPECT_EQ(btfDefinitionName(**Index, "code", &Code), "code");
    EXPECT_EQ(btfDefinitionName(**Index, "count", &Count), "count");
    EXPECT_TRUE(btfDefinitionName(**Index, "node", &External).empty());
    EXPECT_TRUE(btfSameScalarTypes(**Index, Code, Code));
    EXPECT_FALSE(btfSameScalarTypes(**Index, Count, Count));
    EXPECT_FALSE(btfSameScalarTypes(**Index, Code, External));
  }
}

TEST(BTFTypeImport, ScalarWitnessesCheckPointeesBeforeErasingTheType) {
  for (uint32_t Type : {2u, 4u, 6u, 7u, 8u, 10u, 11u, 13u})
    for (bool Result : {false, true}) {
      auto Data = section({
          5,          0x04000000,
          8, // 1 struct node
          0,          0x02000000,
          1, // 2 node *
          32,         0x04000000,
          8, // 3 struct big (same size)
          0,          0x02000000,
          3, // 4 big *
          0,          0x0a000000,
          1, // 5 const node
          0,          0x02000000,
          5, // 6 const node *
          0,          0x02000000,
          7, // 7 pointer cycle
          0,          0x02000000,
          2, // 8 node **
          5,          0x04000000,
          8, // 9 another copy of node
          0,          0x02000000,
          9, // 10 node *
          0,          0x02000000,
          0, // 11 void *
          5,          0x04000000,
          16, // 12 inconsistent size
          0,          0x02000000,
          12, // 13 node *
          0,          0x0d000001,
          2,          10,
          2,          0,
          0x0d000001, Result ? Type : 2,
          15,         Result ? 2 : Type,
          27,         0x0c000001,
          14, // code
          21,         0x0c000000,
          15, // count
      });
      auto Index = indexBTFIntegerCalls(Data, 8);
      ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
      ASSERT_TRUE(btfScalarDefinition(**Index, "count", 8));
      const bool Match = Type == 2 || Type == 6 || Type == 10;
      uint32_t Code = 0, Count = 0, Missing = 0;
      EXPECT_EQ(btfDefinitionName(**Index, "code", &Code), "code");
      EXPECT_EQ(btfDefinitionName(**Index, "count", &Count), "count");
      EXPECT_TRUE(btfDefinitionName(**Index, "absent", &Missing).empty());
      EXPECT_EQ(btfSameScalarTypes(**Index, Code, Count), Match);
      EXPECT_EQ(btfSameScalarTypes(**Index, Count, Code), Match);
      EXPECT_FALSE(btfSameScalarTypes(**Index, Count, Missing));
    }
}

TEST(BTFTypeImport, ParameterStorageMustCoverOneWholeMember) {
  const auto Data = section({
      1,
      0x01000000,
      4,
      0x01000020, // 1 int
      0,
      0x05000002,
      4,
      15,
      1,
      0,
      21,
      1,
      0, // 2 anonymous
         // union
      5,
      0x84000004,
      24, // 3 node
      10,
      1,
      0,
      15,
      1,
      0x07000020,
      0,
      2,
      64,
      21,
      1,
      128,
      0,
      0x0a000000,
      3, // 4 const node
      0,
      0x02000000,
      4, // 5 pointer to const node
      0,
      0x0d000002,
      1,
      10,
      1,
      15,
      5, // 6 prototype
      27,
      0x0c000000,
      6, // 7 code
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  const auto Match = [&](unsigned Offset, unsigned Width) {
    return btfParameterMemberAt(**Index, 7, 1, Offset, Width);
  };
  EXPECT_TRUE(Match(8, 4));
  EXPECT_TRUE(Match(16, 4));
  EXPECT_FALSE(Match(0, 4));
  EXPECT_FALSE(Match(4, 1)); // bit-field
  EXPECT_FALSE(Match(8, 2));
  EXPECT_FALSE(Match(8, 8));
  EXPECT_FALSE(Match(12, 4)); // padding
  EXPECT_FALSE(Match(16, 0));
  EXPECT_FALSE(Match(UINT32_MAX, 4));
  EXPECT_FALSE(btfParameterMemberAt(**Index, 7, 0, 16, 4));
  EXPECT_FALSE(btfParameterMemberAt(**Index, 7, 2, 16, 4));
  EXPECT_FALSE(btfParameterMemberAt(**Index, 6, 1, 16, 4));
  EXPECT_FALSE(btfParameterMemberAt(**Index, 8, 1, 16, 4));
}

TEST(BTFTypeImport, ConsecutiveDefinitionsMayShareAPrototype) {
  const auto Data = section({
      0,  0x0d000000, 0, // 1 void()
      5,  0x0c000001, 1, // 2 node
      10, 0x0c000000, 1, // 3 next
      0,  0x0d000000, 0, // 4 another prototype
      15, 0x0c000001, 4, // 5 flags
      21, 0x0c000002, 4, // 6 count, external
      27, 0x0c000000, 4, // 7 code, duplicated
      27, 0x0c000000, 4, 32, 0x0c000001, 1,
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  EXPECT_TRUE(btfAdjacentDefinitions(**Index, 2, 3));
  EXPECT_TRUE(btfAdjacentDefinitions(**Index, 3, 5));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 2, 5));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 3, 2));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 3, 3));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 4, 5));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 5, 6));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 8, 9));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 9, UINT32_MAX));
}

TEST(BTFTypeImport, ParameterAccessCanEndAtOneWholeEmbeddedMember) {
  for (unsigned Case = 0; Case < 6; ++Case) {
    const auto Data = section({
        1,
        0x01000000,
        4,
        0x01000020, // 1 int
        5,
        Case == 1 ? 0x05000002u : 0x04000002u,
        Case == 2 ? 24u : 12u, // 2 node
        10,
        1,
        0,
        15,
        1,
        64,
        32,
        0x04000002,
        24, // 3 big
        21,
        Case == 3 ? 4u : 2u,
        64,
        15,
        1,
        Case == 4 ? 128u : 160u, // overlap with node.flags?
        0,
        0x02000000,
        3, // 4 big *
        0,
        0x0d000001,
        1,
        10,
        4, // 5 function prototype
        27,
        0x0c000000,
        5, // 6 code
        Case == 5 ? 32u : 36u,
        0x04000002,
        24,
        21,
        2,
        64,
        15,
        1,
        160,
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Match = [&](uint32_t Offset, unsigned Width) {
      return btfParameterMemberAt(**Index, 6, 0, Offset, Width);
    };
    EXPECT_EQ(Match(16, 4), Case == 0) << Case;
    EXPECT_FALSE(Match(12, 4)) << Case;
    EXPECT_FALSE(Match(16, 2)) << Case;
    EXPECT_FALSE(Match(16, 8)) << Case;
    if (!Case) {
      EXPECT_TRUE(Match(8, 4));
      EXPECT_TRUE(Match(20, 4));
    }
  }
}

TEST(BTFTypeImport, RepeatedRecordTagsProveOnlyAnAgreedOuterLayout) {
  // Two translation units refer to different copies of the same int
  // type. A third definition can disagree even on a different member.
  for (unsigned Case = 0; Case < 6; ++Case) {
    const auto Data = section({
        1,
        0x01000000,
        4,
        0x01000020, // 1 int
        1,
        0x01000000,
        4,
        0x01000020, // 2 another int
        5,
        0x04000002,
        16,
        10,
        1,
        0,
        15,
        1,
        64, // 3 node
        5,
        0x04000002,
        16,
        10,
        2,
        0,
        15,
        1,
        64, // 4 node
        0,
        0x02000000,
        3, // 5 node *
        0,
        0x0d000001,
        1,
        10,
        5, // 6
        27,
        0x0c000000,
        6, // 7 code
        5,
        Case == 1 ? 0x05000002u : 0x04000002u,
        Case == 2 ? 20u : 16u,
        Case == 3 ? 21u : 10u,
        Case == 4 ? 5u : 1u,
        0,
        15,
        1,
        Case == 5 ? 96u : 64u,
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_EQ(btfParameterMemberAt(**Index, 7, 0, 8, 4), Case == 0) << Case;
    EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "code").Same, 0u);
  }
}

TEST(BTFTypeImport, AForwardedReceiverUsesOneNamedStructure) {
  for (bool Duplicate : {false, true})
    for (uint32_t Arg : {4u, 5u, 7u, 8u, 9u}) {
      auto Data = section({
          1,
          0x01000000,
          4,
          0x01000020, // 1 int
          5,
          0x04000001,
          4,
          15,
          1,
          0, // 2 struct node
          Duplicate ? 5u : 32u,
          0x04000001,
          4,
          15,
          1,
          0, // 3 another record
          0,
          0x02000000,
          2, // 4 node *
          0,
          0x02000000,
          3, // 5 same layout, different record
          0,
          0x0a000000,
          2, // 6 const node
          0,
          0x02000000,
          6, // 7 const node *
          0,
          0x02000000,
          4, // 8 node **
          0,
          0x02000000,
          0, // 9 void *
          0,
          0x0d000001,
          1,
          10,
          4, // 10 public function type
          0,
          0x0d000001,
          1,
          15,
          Arg, // 11 private function type
          27,
          0x0c000001,
          10, // code
          21,
          0x0c000000,
          11, // count
      });
      auto Index = indexBTFIntegerCalls(Data, 8);
      ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
      EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "count").Same,
                !Duplicate && (Arg == 4 || Arg == 7) ? 1u : 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "missing", "code").Same, 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "missing").Same, 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "count").Different,
                !Duplicate && Arg == 5 ? 1u : 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "count", "code").Different,
                !Duplicate && Arg == 5 ? 1u : 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "missing").Different,
                0u);
    }
}

TEST(BTFTypeImport, LeadingRecordIsNeitherSharedNorAConflict) {
  for (uint32_t Offset : {0u, 32u}) {
    auto Data = section({
        1,  0x01000000, 4, 0x01000020,            // 1 int
        5,  0x04000001, 4, 15,         1, 0,      // 2 struct node
        0,  0x05000001, 4, 10,         2, 0,      // 3 anonymous union with node
        32, 0x04000001, 8, 0,          3, Offset, // 4 struct big
        0,  0x02000000, 2,                        // 5 node *
        0,  0x02000000, 4,                        // 6 big *
        0,  0x0d000001, 1, 15,         5,         // 7 function type
        0,  0x0d000001, 1, 15,         6,         // 8 function type
        27, 0x0c000001, 7,                        // code
        21, 0x0c000000, 8,                        // count
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    for (auto Args : {btfSharedRecordArguments(**Index, "code", "count"),
                      btfSharedRecordArguments(**Index, "count", "code")}) {
      EXPECT_EQ(Args.Same, 0u);
      EXPECT_EQ(Args.Moved, 0u);
      EXPECT_EQ(Args.Destinations[0], 0u);
      EXPECT_EQ(Args.Different, Offset ? 1u : 0u);
    }
  }
}

TEST(BTFTypeImport, SharedRecordsDistinguishEqualAndMovedArguments) {
  auto Data = section({
      1,
      0x01000000,
      4,
      0x01000020, // 1 int
      5,
      0x04000001,
      4,
      15,
      1,
      0, // 2 struct node
      0,
      0x02000000,
      2, // 3 node *
      0,
      0x0a000000,
      2, // 4 const node
      0,
      0x02000000,
      4, // 5 const node *
      0,
      0x0d000008,
      1, // 6 arguments 0, 1, 7
      1,
      3,
      5,
      3,
      10,
      1,
      15,
      1,
      21,
      1,
      27,
      1,
      32,
      1,
      36,
      3,
      0,
      0x0d000008,
      1, // 7 arguments 1, 2, 7
      1,
      1,
      5,
      5,
      10,
      5,
      15,
      1,
      21,
      1,
      27,
      1,
      32,
      1,
      36,
      3,
      0,
      0x0d000002,
      1,
      10,
      1,
      15,
      3, // 8
         // only
         // argument
         // 1
      27,
      0x0c000001,
      6, // code
      21,
      0x0c000000,
      7, // count
      32,
      0x0c000000,
      8, // big
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "count").Same, 0x82u);
  EXPECT_EQ(btfSharedRecordArguments(**Index, "count", "code").Same, 0x82u);
  EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "big").Same, 2u);
  EXPECT_EQ(btfSharedRecordArguments(**Index, "big", "count").Same, 2u);
}

TEST(BTFTypeImport, MovedRecordRequiresTheSameParameterName) {
  for (uint32_t Name : {0u, 10u, 15u, 0xffffu}) {
    auto Data = section({
        1,  0x01000000, 4, 0x01000020,           // 1 int
        5,  0x04000001, 4, 15,         1, 0,     // 2 struct node
        0,  0x02000000, 2,                       // 3 node *
        0,  0x0d000002, 1, 15,         1, 10, 3, // 4 node * at position 1
        0,  0x0d000001, 1, Name,       3,        // 5 node * at position 0
        27, 0x0c000001, 4,                       // code
        21, 0x0c000000, 5,                       // count
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Forward = btfSharedRecordArguments(**Index, "code", "count");
    EXPECT_EQ(Forward.Same, 0u);
    EXPECT_EQ(Forward.Moved, Name == 10 ? 2u : 0u);
    EXPECT_EQ(Forward.Destinations[1], Name == 10 ? 1u : 0u);
    const auto Back = btfSharedRecordArguments(**Index, "count", "code");
    EXPECT_EQ(Back.Same, 0u);
    EXPECT_EQ(Back.Moved, Name == 10 ? 1u : 0u);
    EXPECT_EQ(Back.Destinations[0], Name == 10 ? 2u : 0u);
  }
}

TEST(BTFTypeImport, ScalarDeclarationsRequireNamedFixedArguments) {
  // Legacy producers may call every definition static. The caller of
  // this API still has to establish its binding in the image.
  for (uint32_t Linkage : {0u, 1u, 2u})
    for (uint32_t Last : {0u, 1u, 4u, 5u})
      for (uint32_t Name : {0u, 10u, 15u, 0xffffffffu}) {
        auto Data = section({
            1,    0x01000000,           4, 0x01000020, // 1 int
            0,    0x02000000,           1,             // 2 int *
            0,    0x0a000000,           2,             // 3 qualified pointer
            5,    0x04000001,           4, 21,         1, 0, // 4 struct
            0,    0x01000000,           4, 24, // 5 partial integer
            0,    0x0d000002,           1, 10,         3, Name,
            Last,                          // 6 prototype
            27,   0x0c000000 | Linkage, 6, // 7 code
        });
        auto Index = indexBTFIntegerCalls(Data, 8);
        ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
        EXPECT_FALSE(btfScalarDefinition(**Index, "code", 1));
        auto Def = btfScalarDefinition(**Index, "code", 8);
        ASSERT_EQ(bool(Def), Linkage != 2 && Last == 1 && Name == 15);
        EXPECT_EQ(bool(btfScalarDefinition(**Index, "code", 8, true)),
                  Linkage == 0 && Last == 1 && Name == 15);
        if (!Def)
          continue;
        Index->reset();
        std::fill(Data.begin(), Data.end(), 0);
        ASSERT_EQ(Def->Parameters.size(), 2u);
        EXPECT_EQ(Def->Parameters[0].Name, "next");
        EXPECT_EQ(Def->Parameters[0].Type.Bytes, 8);
        EXPECT_TRUE(Def->Parameters[0].Type.Pointer);
        EXPECT_EQ(Def->Parameters[1].Name, "flags");
        EXPECT_EQ(Def->Parameters[1].Type.Bytes, 4);
        EXPECT_TRUE(Def->Parameters[1].Type.Signed);
        EXPECT_EQ(Def->Result.Bytes, 4);
        EXPECT_TRUE(Def->Result.Signed);
      }
}

TEST(BTFTypeImport, UnflaggedSignedCharKeepsItsExplicitSign) {
  constexpr uint32_t Signed = sizeof(Names) - sizeof("signed char");
  constexpr uint32_t Plain = sizeof(Names) - sizeof("char");
  for (uint32_t Name : {Signed, Plain, 0u}) {
    auto Data = section({
        Name,
        0x01000000,
        1,
        8, // byte without encoding flags
        0,
        0x0d000001,
        1,
        10,
        1, // byte (byte next)
        27,
        0x0c000001,
        2, // code
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Def = btfScalarDefinition(**Index, "code", 8);
    ASSERT_TRUE(Def);
    ASSERT_EQ(Def->Parameters.size(), 1u);
    EXPECT_EQ(Def->Result.Signed, Name == Signed);
    EXPECT_EQ(Def->Parameters[0].Type.Signed, Name == Signed);
  }
}

TEST(BTFTypeImport, CallbackRequiresTheWholeTypedPointerPath) {
  for (uint32_t Info : {0x04000001u, 0x05000001u, 0x84000001u})
    for (uint32_t Parameter : {0u, 1u}) {
      const auto Data = section({
          1,          0x01000000, 4,
          0x01000020, // 1 int
          0,          0x0d000001, 0,
          0,          Parameter,     // 2 void(int) or variadic
          0,          0x02000000, 2, // 3 callback pointer
          0,          Info,       8,
          0,          3,          Info >> 31 ? 0x01000000u : 0u, // 4 member
          0,          0x0a000000, 4, // 5 const record
          0,          0x02000000, 5, // 6 pointer to the record
          5,          0x04000001, 16,
          10,         6,          64, // 7 node.next
          0,          0x02000000, 7,  // 8 node *
          0,          0x0d000001, 1,
          0,          8,             // 9 int(node *)
          27,         0x0c000001, 9, // 10 code
      });
      auto Index = indexBTFIntegerCalls(Data, 8);
      ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
      EXPECT_FALSE(btfIntegerCallback(**Index, "code", 1, {8, 0}, 6));
      EXPECT_FALSE(btfIntegerCallback(**Index, "code", 0, {8}, 6));
      EXPECT_FALSE(btfIntegerCallback(**Index, "code", 0, {4, 0}, 6));
      const auto Callback = btfIntegerCallback(**Index, "code", 0, {8, 0}, 6);
      ASSERT_EQ(bool(Callback), Info == 0x04000001u && Parameter == 1);
      EXPECT_EQ(bool(btfRecordCallback(**Index, "node", 16, {8, 0}, 6)),
                bool(Callback));
      EXPECT_FALSE(btfRecordCallback(**Index, "node", 16, {8, 4}, 6));
      EXPECT_FALSE(btfRecordCallback(**Index, "node", 8, {8, 0}, 6));
      EXPECT_FALSE(btfRecordCallback(**Index, "node", 16, {8, 0, 0}, 6));
      if (Callback) {
        EXPECT_EQ(Callback->ResultBytes, 0u);
        ASSERT_EQ(Callback->Widths.size(), 1u);
        EXPECT_EQ(Callback->Widths[0], 4u);
      }
    }
}

TEST(BTFTypeImport, CallbackThroughNamedArgumentOfVariadicOwner) {
  // show(ctx, fmt, ...) dispatches ctx->showfn(ctx, fmt, list).
  // Only the owner is variadic. Its ellipsis is never a receiver.
  const auto Data = section({
      0,  0x02000000, 0,                    // 1 void *
      0,  0x0d000003, 0, 0,  5, 0, 1, 0, 1, // 2 void(node *, void *, void *)
      0,  0x02000000, 2,                    // 3 callback pointer
      5,  0x04000001, 8, 10, 3, 0,          // 4 node
      0,  0x02000000, 4,                    // 5 node *
      0,  0x0d000003, 0, 0,  5, 0, 1, 0, 0, // 6 variadic owner
      27, 0x0c000001, 6,                    // 7 code
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  const auto CB = btfIntegerCallback(**Index, "code", 0, {0}, 6);
  ASSERT_TRUE(CB);
  EXPECT_EQ(CB->Widths.size(), 3u);
  EXPECT_EQ(CB->ResultBytes, 0u);
  EXPECT_FALSE(btfIntegerCallback(**Index, "code", 2, {0}, 6));
  EXPECT_FALSE(btfGuardedSelfCallback(**Index, "code", 0, 0, 6));
}

TEST(BTFTypeImport, InlineRecordDoesNotRequireAnotherPointerLoad) {
  // The first parameter is in the first register regardless of a later
  // by-value aggregate. The aggregate itself cannot serve as a pointer.
  for (uint32_t Info : {0x04000001u, 0x05000001u, 0x84000001u}) {
    const auto Data = section({
        1,          0x01000000, 4,
        0x01000020, // 1 int
        0,          0x0d000001, 1,
        0,          1,             // 2 int(int)
        0,          0x02000000, 2, // 3 callback pointer
        0,          0x04000001, 16,
        0,          3,          64, // 4 embedded ops
        0,          0x0a000000, 4,  // 5 const ops
        5,          Info,       24,
        10,         5,          Info >> 31 ? 0x01000040u : 64u, // 6 node
        0,          0x02000000, 6,                              // 7 node *
        0,          0x0d000002, 1,
        0,          7,          0,
        4,                         // 8 int(node *, ops)
        27,         0x0c000001, 8, // 9 code
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Callback = btfIntegerCallback(**Index, "code", 0, {16}, 6);
    ASSERT_EQ(bool(Callback), Info == 0x04000001u);
    EXPECT_EQ(bool(btfRecordCallback(**Index, "node", 24, 16, 6)),
              bool(Callback));
    EXPECT_FALSE(btfRecordCallback(**Index, "other", 24, 16, 6));
    EXPECT_FALSE(btfRecordCallback(**Index, "node", 32, 16, 6));
    EXPECT_FALSE(btfRecordCallback(**Index, "node", 24, 15, 6));
    EXPECT_FALSE(btfRecordCallback(**Index, "node", 24, 16, 0));
    EXPECT_FALSE(btfIntegerCallback(**Index, "code", 0, {8, 8}, 6));
    EXPECT_FALSE(btfIntegerCallback(**Index, "code", 0, {15}, 6));
    EXPECT_FALSE(btfIntegerCallback(**Index, "code", 1, {8}, 6));
  }
}

TEST(BTFTypeImport, EmbeddedCallbackRequiresAnUnambiguousExtent) {
  for (uint32_t Offset : {0u, 32u, 64u, 96u, 128u}) {
    const auto Data = section({
        0,  0x0d000000, 0,                          // 1 void(void)
        0,  0x02000000, 1,                          // 2 callback pointer
        0,  0x04000001, 8,  0, 2, 0,                // 3 embedded ops
        5,  0x04000002, 24, 0, 3, 64, 0, 2, Offset, // 4 node
        0,  0x02000000, 4,                          // 5 node *
        0,  0x0d000001, 0,  0, 5,                   // 6 void(node *)
        27, 0x0c000001, 6,
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_EQ(bool(btfIntegerCallback(**Index, "code", 0, {8}, 6)),
              Offset == 0 || Offset == 128);
  }
}

TEST(BTFTypeImport, UniqueDefinitionSpellingIsStableAcrossQueryBuffers) {
  const auto Data = section({
      0,
      0x0d000000,
      0, // 1 void()
      5,
      0x0c000000,
      1, // 2 node, local
      10,
      0x0c000001,
      1, // 3 next, global
      15,
      0x0c000002,
      1, // 4 flags, external
      21,
      0x0c000000,
      1, // 5 count, ambiguous
      21,
      0x0c000000,
      1,
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(static_cast<bool>(Index)) << llvm::toString(Index.takeError());
  std::string Query = "node";
  EXPECT_EQ(btfTypeCount(**Index), 7u);
  uint32_t ID = 0;
  const auto Node = btfDefinitionName(**Index, Query, &ID);
  ASSERT_EQ(Node, "node");
  ASSERT_EQ(ID, 2u);
  EXPECT_NE(Node.data(), Query.data());
  EXPECT_TRUE(btfScalarDefinitionByID(**Index, ID, 8, /*RequireStatic=*/true));
  Query = "next";
  EXPECT_EQ(Node.data(), btfDefinitionName(**Index, "node").data());
  EXPECT_EQ(Node, "node");
  EXPECT_EQ(btfDefinitionName(**Index, Query, &ID), "next");
  ASSERT_EQ(ID, 3u);
  EXPECT_TRUE(btfScalarDefinitionByID(**Index, ID, 8));
  EXPECT_FALSE(btfScalarDefinitionByID(**Index, ID, 8, /*RequireStatic=*/true));
  for (const auto *Missing : {"count", "flags", "absent"}) {
    ID = 2;
    EXPECT_TRUE(btfDefinitionName(**Index, Missing, &ID).empty());
    EXPECT_EQ(ID, 0u);
  }
  EXPECT_TRUE(btfSameScalarTypes(**Index, 2, 3));
  for (uint32_t Bad : {0u, 1u, 4u, 5u, 6u, 7u, UINT32_MAX}) {
    EXPECT_FALSE(btfScalarDefinitionByID(**Index, Bad, 8));
    EXPECT_FALSE(btfSameScalarTypes(**Index, 2, Bad));
    EXPECT_FALSE(btfSameScalarTypes(**Index, Bad, 3));
    EXPECT_FALSE(btfSameScalarTypes(**Index, Bad, Bad));
  }
}

TEST(BTFTypeImport, RepeatedSpellingsUseTextAcrossStringOffsets) {
  // A function can have the same spelling as a record. Three separate
  // FUNC strings for "node" must still exclude all three function IDs.
  auto Data = section({
      0,
      0x0d000000,
      0, // 1 void()
      5,
      0x0c000000,
      1, // 2 node
      10,
      0x04000000,
      0, // 3 struct next
      10,
      0x0c000001,
      1, // 4 next
      uint32_t(sizeof(Names)),
      0x0c000001,
      1, // 5 node
      15,
      0x0c000002,
      1, // 6 flags, extern
      uint32_t(sizeof(Names) + 5),
      0x0c000000,
      1, // 7 node
  });
  constexpr char More[] = "node\0node";
  Data.insert(Data.end(), More, More + sizeof(More));
  llvm::support::endian::write32le(Data.data() + 20,
                                   sizeof(Names) + sizeof(More));
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(static_cast<bool>(Index)) << llvm::toString(Index.takeError());
  EXPECT_TRUE(btfDefinitionName(**Index, "node").empty());
  EXPECT_TRUE(btfDefinitionName(**Index, "flags").empty());
  EXPECT_TRUE(btfDefinitionName(**Index, "nex").empty());
  EXPECT_EQ(btfDefinitionName(**Index, "next"), "next");
  for (uint32_t ID : {2u, 5u, 7u})
    EXPECT_FALSE(btfScalarDefinitionByID(**Index, ID, 8));
  unsigned Visits = 0;
  auto Error = visitBTFIntegerFunctions(Data, 8,
                                        [&](llvm::StringRef Name,
                                            llvm::ArrayRef<uint16_t> Widths,
                                            bool Variadic) {
                                          EXPECT_EQ(Name, "next");
                                          EXPECT_TRUE(Widths.empty());
                                          EXPECT_FALSE(Variadic);
                                          ++Visits;
                                        });
  ASSERT_FALSE(Error) << llvm::toString(std::move(Error));
  EXPECT_EQ(Visits, 1u);
}

TEST(BTFTypeImport, PointerPositionsKeepTheirTargetsAndEnumTags) {
  const auto Data = section({
      1,  0x01000000, 4, 0x01000020,    // 1 int
      5,  0x04000000, 0,                // 2 empty struct node
      0,  0x02000000, 2,                // 3 node *
      0,  0x02000000, 1,                // 4 int *
      15, 0x06000001, 4, 32,         1, // 5 enum flags
      0,  0x0d000000, 0,                // 6 void()
      0,  0x02000000, 6,                // 7 void (*)(void)
      0,  0x0d000004, 5, 10,         3,          21, 4,          36,
      7,  32,         3, 27,         0x0c000000, 8,                  // 9 code
      0,  0x0d000001, 3, 10,         3,          10, 0x0c000000, 10, // 11 next
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(static_cast<bool>(Index)) << llvm::toString(Index.takeError());
  using Target = BTFPointerTarget;
  EXPECT_TRUE(btfEmptyStruct(**Index, "node"));
  EXPECT_FALSE(btfEmptyStruct(**Index, "flags"));
  EXPECT_TRUE(btfPointsTo(**Index, "code", 0, Target::Struct, "node"));
  EXPECT_TRUE(btfPointsTo(**Index, "code", 1, Target::Integer, "int"));
  EXPECT_TRUE(btfPointsTo(**Index, "code", 2, Target::Function, ""));
  EXPECT_FALSE(btfPointsTo(**Index, "code", 0, Target::Integer, "node"));
  EXPECT_FALSE(btfPointsTo(**Index, "code", 2, Target::Struct, "node"));
  EXPECT_FALSE(btfPointsTo(**Index, "code", 4, Target::Struct, "node"));
  EXPECT_TRUE(btfReturnsNamedEnum(**Index, "code", "flags"));
  EXPECT_FALSE(btfReturnsNamedEnum(**Index, "code", "count"));
  EXPECT_FALSE(btfReturnsNamedEnum(**Index, "next", "node"));
  EXPECT_TRUE(btfSamePointerPositions(**Index, "code", 1, 4));
  EXPECT_TRUE(btfSamePointerPositions(**Index, "next", 0, 1));
  EXPECT_FALSE(btfSamePointerPositions(**Index, "code", 0, 1));
  EXPECT_FALSE(btfSamePointerPositions(**Index, "code", 1, 2));
  EXPECT_FALSE(btfSamePointerPositions(**Index, "code", 1, 5));
}

TEST(BTFTypeImport, SelfPointerPairChecksNamesLayoutAndIdentity) {
  for (uint32_t Width : {4u, 8u}) {
    const auto Data = section({
        5,
        0x04000002,
        2 * Width,
        10,
        2,
        0,
        15,
        3,
        8 * Width, // node
        0,
        0x02000000,
        1, // node *
        0,
        0x0a000000,
        2, // node *const
    });
    auto Index = indexBTFIntegerCalls(Data, Width);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_TRUE(btfSelfPointerPair(**Index, "node", "next", "flags"));
    EXPECT_FALSE(btfSelfPointerPair(**Index, "node", "flags", "next"));
    EXPECT_FALSE(btfSelfPointerPair(**Index, "node", "next", "flag"));
    EXPECT_FALSE(btfSelfPointerPair(**Index, "node", "next", "next"));
    EXPECT_FALSE(btfSelfPointerPair(**Index, "other", "next", "flags"));
  }
  for (auto Data : {
           section({5, 0x04000002, 16, 10, 2, 0, 15, 2, 32, 0, 0x02000000, 1}),
           section({5, 0x04000002, 24, 10, 2, 0, 15, 2, 64, 0, 0x02000000, 1}),
           section({5, 0x04000002, 16, 10, 2, 0, 15, 3, 64, 0, 0x02000000, 1, 0,
                    0x02000000, 0}),
           section({5, 0x04000002, 16, 10, 2, 0, 15, 2, 64, 0, 0x02000000, 1, 5,
                    0x04000000, 0}),
       }) {
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_FALSE(btfSelfPointerPair(**Index, "node", "next", "flags"));
  }
}

TEST(BTFTypeImport, EmptyStructRequiresAUniqueCompleteDefinition) {
  for (auto Data : {section({5, 0x04000000, 0, 5, 0x04000000, 0}),
                    section({5, 0x04000000, 8}), section({5, 0x07000000, 0}),
                    section({5, 0x05000000, 0})}) {
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(static_cast<bool>(Index)) << llvm::toString(Index.takeError());
    EXPECT_FALSE(btfEmptyStruct(**Index, "node"));
  }
}

TEST(BTFTypeImport, OnlyUniqueScalarDefinitionsBindOperands) {
  auto Data = section({
      1,  0x01000000, 4, 0x01000020,          // 1 int
      0,  0x02000000, 1,                      // 2 pointer
      5,  0x08000000, 1,                      // 3 typedef
      0,  0x0d000002, 0, 0,          2, 0, 3, // 4 void(pointer, typedef)
      5,  0x0c000001, 4,                      // 5 global
      10, 0x0c000002, 4,                      // 6 external
      15, 0x0c000001, 4,                      // 7 ambiguous
      15, 0x0c000001, 4,                      // 8
      0,  0x0d000002, 1, 0,          2, 0, 0, // 9 variadic
      21, 0x0c000001, 9,
  });
  unsigned Visits = 0;
  auto Visit = [&](llvm::StringRef Name, llvm::ArrayRef<uint16_t> Widths,
                   bool Variadic) {
    ++Visits;
    if (Variadic) {
      EXPECT_EQ(Name, "count");
      EXPECT_EQ(Widths.vec(), (std::vector<uint16_t>{8}));
    } else {
      EXPECT_EQ(Name, "node");
      EXPECT_EQ(Widths.vec(), (std::vector<uint16_t>{8, 4}));
    }
  };
  auto Error = visitBTFIntegerFunctions(Data, 8, Visit);
  ASSERT_FALSE(Error) << llvm::toString(std::move(Error));
  EXPECT_EQ(Visits, 2u);
  // A bad type reference at the end invalidates the whole stream.
  llvm::support::endian::write32le(Data.data() + 24 + 38 * 4, 999);
  Error = visitBTFIntegerFunctions(Data, 8, Visit);
  EXPECT_TRUE(bool(Error));
  llvm::consumeError(std::move(Error));
  EXPECT_EQ(Visits, 2u);
}
