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

#include <cstdint>
#include <string>
#include <vector>

using namespace neverd::types;

namespace {
constexpr char Names[] = "\0int\0node\0next\0flags\0count\0code\0big\0callback";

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
