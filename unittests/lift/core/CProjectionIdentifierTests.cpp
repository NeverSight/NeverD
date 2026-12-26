//===- CProjectionIdentifierTests.cpp - Stable source names --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Source identifier collisions must retain their first-free spelling across
/// explicit reservations, canonicalization and independent writer copies.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/CIdentifier.h"
#include "gtest/gtest.h"

#include <utility>

using namespace neverd;

TEST(CProjectionIdentifiers, ExplicitSuffixesKeepTheFirstFreeSpelling) {
  CProjectionIdentifierAllocator Names;
  for (const auto &[Input, Expected] : {
           std::pair{"value_3", "value_3"},
           {"value", "value"},
           {"value", "value_2"},
           {"value", "value_4"},
           {"value_2", "value_2_2"},
           {"value_2_2", "value_2_2_2"},
           {"value", "value_5"},
           {"value_5", "value_5_2"},
       })
    EXPECT_EQ(Names.allocateVerbatim(Input), Expected) << Input;
}

TEST(CProjectionIdentifiers, CanonicalizationSharesTheCollisionDomain) {
  CProjectionIdentifierAllocator Names;
  EXPECT_EQ(Names.allocate("alpha_beta_2"), "alpha_beta_2");
  EXPECT_EQ(Names.allocate("alpha.beta"), "alpha_beta");
  EXPECT_EQ(Names.allocate("alpha-beta"), "alpha_beta_3");
  EXPECT_EQ(Names.allocateVerbatim("alpha_beta"), "alpha_beta_4");
  EXPECT_EQ(Names.allocate("", "alpha_beta"), "alpha_beta_5");
}

TEST(CProjectionIdentifiers, AnObjectLocalToAFunctionKeepsItsOwnName) {
  // The function and the static object inside it take different names; the
  // object once took the function's. Below its first scope a name drops the
  // anonymous namespace, as a class member's does.
  EXPECT_EQ(canonicalizeCProjectionIdentifier(
                "_ZN12_GLOBAL__N_113anchor_probesEv"),
            "anonymous_namespace_anchor_probes");
  EXPECT_EQ(canonicalizeCProjectionIdentifier(
                "_ZZN12_GLOBAL__N_113anchor_probesEvE7anchors"),
            "anchor_probes_anchors");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZNK3Foo3getEvE5cache"),
            "Foo_get_cache");
  // Two objects of one name in one function: the second has discriminator 0.
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZ4mainE1x"), "main_x");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZ4mainE1x_0"), "main_x_0");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZ4mainE1x__12_"),
            "main_x_12");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZGVZ4mainE1x_0"),
            "main_x_0_guard");
  // An object's own name may end like a discriminator.
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZ4mainE3x_0"), "main_x_0");
}

TEST(CProjectionIdentifiers, CopiesMovesAndResetKeepIndependentReservations) {
  CProjectionIdentifierAllocator Names;
  EXPECT_EQ(Names.allocateVerbatim("value"), "value");
  EXPECT_EQ(Names.allocateVerbatim("value"), "value_2");
  EXPECT_EQ(Names.allocateVerbatim("value_3"), "value_3");
  auto Copy = Names;
  EXPECT_EQ(Names.allocateVerbatim("value_4"), "value_4");
  EXPECT_EQ(Names.allocateVerbatim("value"), "value_5");
  EXPECT_EQ(Copy.allocateVerbatim("value"), "value_4");
  Copy = Names;
  EXPECT_EQ(Copy.allocateVerbatim("value"), "value_6");
  auto Moved = std::move(Copy);
  EXPECT_EQ(Moved.allocateVerbatim("value"), "value_7");
  EXPECT_EQ(Names.allocateVerbatim("value"), "value_6");
  Names = CProjectionIdentifierAllocator{};
  EXPECT_EQ(Names.allocateVerbatim("value"), "value");
  EXPECT_EQ(Names.allocateVerbatim("value"), "value_2");
}

TEST(CProjectionIdentifiers, DenseCollisionsPreserveEveryReservedName) {
  CProjectionIdentifierAllocator Names;
  for (unsigned I = 2; I <= 1024; I += 2) {
    const std::string Reserved = "nd_store_" + std::to_string(I);
    ASSERT_EQ(Names.allocateVerbatim(Reserved), Reserved);
  }
  EXPECT_EQ(Names.allocateVerbatim("nd_store"), "nd_store");
  for (unsigned I = 1; I <= 2048; ++I) {
    const unsigned Suffix = I < 512 ? 2 * I + 1 : I + 513;
    EXPECT_EQ(Names.allocateVerbatim("nd_store"),
              "nd_store_" + std::to_string(Suffix));
  }
}

TEST(CProjectionIdentifiers, LookupAndSuffixCursorSurviveGrowth) {
  CProjectionIdentifierAllocator Names;
  // The input is a non-null-terminated substring, larger than a small string.
  const std::string Storage = "Xlong_identifier_for_a_globalY";
  const llvm::StringRef Identifier =
      llvm::StringRef(Storage).drop_front().drop_back();
  EXPECT_EQ(Names.allocateVerbatim(Identifier), Identifier.str());
  for (unsigned Suffix = 2; Suffix <= 4096; ++Suffix) {
    const std::string Expected =
        Identifier.str() + "_" + std::to_string(Suffix);
    ASSERT_EQ(Names.allocateVerbatim(Identifier), Expected);
    EXPECT_TRUE(Names.holds(Expected));
    EXPECT_TRUE(Names.holds(Identifier));
  }
  auto Copy = Names;
  const std::string Next = Identifier.str() + "_4097";
  EXPECT_FALSE(Names.holds(Next));
  EXPECT_EQ(Copy.allocateVerbatim(Identifier), Next);
  EXPECT_TRUE(Copy.holds(Next));
  EXPECT_FALSE(Names.holds(Next));
  EXPECT_EQ(Names.allocateVerbatim(Identifier), Next);
}

TEST(CProjectionIdentifiers, NullEmptyInputUsesFallbackAndSafeLookup) {
  CProjectionIdentifierAllocator Names;
  const llvm::StringRef Empty;
  EXPECT_FALSE(Names.holds(Empty));
  EXPECT_EQ(Names.allocate(Empty, "fallback"), "fallback");
  EXPECT_EQ(Names.allocate("", "fallback"), "fallback_2");
  EXPECT_FALSE(Names.holds(Empty));
  auto Copy = Names;
  auto Moved = std::move(Copy);
  EXPECT_EQ(Moved.allocate(Empty, "fallback"), "fallback_3");
  EXPECT_EQ(Names.allocate(Empty, "fallback"), "fallback_3");
}
