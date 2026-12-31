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

#include <string>
#include <utility>
#include <vector>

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

TEST(CProjectionIdentifiers, RepeatedUsesDoNotReserveNewSpellings) {
  CProjectionIdentifierAllocator Names;
  Names.reserveName("va.result");
  Names.reserveName("va_result");
  EXPECT_FALSE(Names.holds("va_result_2"));
  EXPECT_EQ(Names.allocate("va_result"), "va_result_2");
  Names.reserveName("va_result_2");
  Names.reserveName("va_result_4");
  EXPECT_EQ(Names.allocate("va_result"), "va_result_3");
  EXPECT_EQ(Names.allocate("va_result"), "va_result_5");
}

TEST(CProjectionIdentifiers, PartialTemplateNamesRetainTheFunctionStem) {
  // A debug record can end after the template arguments. Preserve the
  // identifier without treating the decoration as a full signature.
  EXPECT_EQ(canonicalizeCProjectionIdentifier("??$select_key@V?$Index@H@@@"),
            "select_key");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("??$select_key@H@table@@YAHH@Z"),
            "table_select_key");
  EXPECT_TRUE(msvcDecorationStem("??$@H@").empty());
  EXPECT_TRUE(msvcDecorationStem("??$unclosed").empty());
}

TEST(CProjectionIdentifiers, AnObjectLocalToAFunctionKeepsItsOwnName) {
  // The function and the static object inside it take different names; the
  // object once took the function's.
  EXPECT_EQ(
      canonicalizeCProjectionIdentifier("_ZN12_GLOBAL__N_113anchor_probesEv"),
      "anchor_probes");
  EXPECT_EQ(canonicalizeCProjectionIdentifier(
                "_ZZN12_GLOBAL__N_113anchor_probesEvE7anchors"),
            "anchor_probes_anchors");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZNK3Foo3getEvE5cache"),
            "Foo_get_cache");
  // Two objects of one name in one function: the second has discriminator 0.
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZ4mainE1x"), "main_x");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZ4mainE1x_0"), "main_x_0");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZ4mainE1x__12_"), "main_x_12");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZGVZ4mainE1x_0"),
            "main_x_0_guard");
  // An object's own name may end like a discriminator.
  EXPECT_EQ(canonicalizeCProjectionIdentifier("_ZZ4mainE3x_0"), "main_x_0");
}

TEST(CProjectionIdentifiers, AMicrosoftNameReadsAlikeDecoratedAndInWords) {
  // Debug information gives a function either name, and one unit may hold
  // both: the symbol of an import and the name of a definition.
  struct {
    const char *Decorated, *Words, *Identifier;
  } Names[] = {
      {"??0Shop@@QEAA@H@Z", "Shop::Shop", "Shop_ctor"},
      {"??$?0H@Shop@@QEAA@H@Z", "Shop::Shop<int>", "Shop_ctor"},
      {"??1?$Shelf@H@store@@QEAA@XZ", "store::Shelf<int>::~Shelf<int>",
       "store_Shelf_dtor"},
      {"?sum@?$Shelf@H@store@@QEAAHXZ", "store::Shelf<int>::sum",
       "store_Shelf_sum"},
      {"??$pick@H@store@@YAHH@Z", "store::pick<int>", "store_pick"},
      {"??4Shop@@QEAAAEAV0@AEBV0@@Z", "Shop::operator=", "Shop_assign"},
      {"??8Shop@@QEBA_NAEBUStockNumber@@@Z", "Shop::operator==", "Shop_equal"},
      {"??YShop@@QEAAAEAV0@H@Z", "Shop::operator+=", "Shop_add_assign"},
      {"??BShop@@QEBA_NXZ", "Shop::operator bool", "Shop_to_bool"},
      {"??M@YA_NAEBUKey@@0@Z", "operator<", "operator_less"},
      {"??2@YAPEAX_K@Z", "operator new", "operator_new"},
      {"??2Shop@@SAPEAX_K@Z", "Shop::operator new", "Shop_new"},
      {"??RShop@@QEAAHH@Z", "Shop::operator()", "Shop_call"},
      // What the compiler makes for a class, a cast or a static object.
      {"??_GShop@@UEAAPEAXI@Z", "Shop::`scalar deleting destructor'",
       "Shop_scalar_deleting_destructor"},
      {"??_EShop@@UEAAPEAXI@Z", "Shop::`vector deleting destructor'",
       "Shop_vector_deleting_destructor"},
      {"??_7Shop@@6B@", "Shop::`vftable'", "Shop_vftable"},
      {"??_7Shop@@6BBase@@@", "Shop::`vftable'{for `Base'}",
       "Shop_vftable_for_Base"},
      {"??_9Shop@@$BCI@AA", "Shop::`vcall'{40, {flat}}", "Shop_vcall_40"},
      {"??__EShelf@@YAXXZ", "`dynamic initializer for 'Shelf''",
       "dynamic_initializer_for_Shelf"},
      // What has no name has a number, and what is in a function its scope.
      {"??R<lambda_1>@?1??sell@@YAXXZ@QEBA@XZ",
       "`sell'::`2'::<lambda_1>::operator()", "sell_2_lambda_1_call"},
      {"?Count@?1??sell@Shop@@QEAAHXZ@4HA", "`Shop::sell'::`2'::Count",
       "Shop_sell_2_Count"},
      {"?go@?A0x1234abcd@@YAXXZ", "`anonymous namespace'::go", "go"},
      {"?go@?A0x1234abcd@store@@YAXXZ", "store::`anonymous namespace'::go",
       "store_go"},
  };
  for (const auto &[Decorated, Words, Identifier] : Names) {
    EXPECT_EQ(canonicalizeCProjectionIdentifier(Decorated), Identifier)
        << Decorated;
    EXPECT_EQ(canonicalizeCProjectionIdentifier(Words), Identifier) << Words;
    EXPECT_EQ(
        canonicalizeCProjectionIdentifier("__imp_" + std::string(Decorated)),
        Identifier)
        << Decorated;
  }
  // A word that only starts like an operator, and a name of C.
  EXPECT_EQ(canonicalizeCProjectionIdentifier("operator_x"), "operator_x");
  EXPECT_EQ(canonicalizeCProjectionIdentifier("Shop_ctor"), "Shop_ctor");
  // A decorated name that does not demangle still has its plain names.
  EXPECT_EQ(canonicalizeCProjectionIdentifier("?sum@Shop"), "Shop_sum");
}

TEST(CProjectionIdentifiers, AnItaniumNameKeepsWhatHoldsIt) {
  for (const auto &[Symbol, Identifier] : {
           // A result type in front of an instance is not part of its name.
           std::pair{"_ZN5store4pickIiEET_S1_", "store_pick"},
           {"_ZN5store12_GLOBAL__N_12goEv", "store_go"},
           {"_ZN5store12_GLOBAL__N_14ShopD1Ev", "store_Shop_dtor"},
           {"_ZZN5store4sellEvENK3$_0clEv", "store_sell_0_call"},
           {"_ZTIN12_GLOBAL__N_14ShopE", "Shop_typeinfo"},
           {"_ZNSaIcED1Ev", "std_allocator_dtor"},
       })
    EXPECT_EQ(canonicalizeCProjectionIdentifier(Symbol), Identifier) << Symbol;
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

TEST(CProjectionIdentifiers, LocalScopesKeepTheNamesAtTheirCreation) {
  CProjectionIdentifierAllocator Unit;
  Unit.allocateVerbatim("word_3");
  Unit.allocateVerbatim("word");
  Unit.allocateVerbatim("word");
  auto First = Unit.localScope();
  auto Second = Unit.localScope();
  EXPECT_EQ(First.allocate("word"), "word_4");
  EXPECT_EQ(First.allocate("word_4"), "word_4_2");
  EXPECT_EQ(Second.allocate("word"), "word_4");
  EXPECT_FALSE(Unit.holds("word_4"));
  EXPECT_EQ(Unit.allocate("word"), "word_4");
  EXPECT_EQ(Unit.allocate("late"), "late");
  EXPECT_EQ(Second.allocate("late"), "late");
  EXPECT_FALSE(First.holds("late"));
  auto Later = Unit.localScope();
  EXPECT_EQ(Later.allocate("late"), "late_2");
  EXPECT_EQ(Later.allocate("word"), "word_5");
  auto Child = First.localScope();
  EXPECT_EQ(Child.allocate("word.4"), "word_4_3");
  EXPECT_EQ(First.allocate("word.4"), "word_4_3");
  EXPECT_FALSE(Second.holds("word_4_2"));
  Unit = {};
  EXPECT_FALSE(Unit.holds("word"));
  EXPECT_EQ(Child.allocate("word"), "word_5");
  EXPECT_TRUE(Later.holds("word_2"));
}

TEST(CProjectionIdentifiers, LocalScopeMatchesACopyIncludingEnumeration) {
  CProjectionIdentifierAllocator Unit;
  const auto List = [](const CProjectionIdentifierAllocator &Names) {
    std::vector<std::string> Result;
    Names.forEach([&](llvm::StringRef Name) { Result.push_back(Name.str()); });
    return Result;
  };
  for (unsigned I = 1; I < 128; ++I)
    Unit.allocateVerbatim("tmp_" + std::to_string(I * 2));
  Unit.allocateVerbatim("tmp");
  for (unsigned Pass = 0; Pass < 3; ++Pass) {
    auto Copy = Unit;
    auto Local = Unit.localScope();
    for (unsigned I = 0; I < 128; ++I) {
      const auto Raw = I % 3 ? "tmp" : "tmp." + std::to_string(I);
      EXPECT_EQ(Local.allocate(Raw), Copy.allocate(Raw));
    }
    EXPECT_EQ(List(Local), List(Copy));
    EXPECT_EQ(List(Local.localScope()), List(Copy));
    Unit.allocateVerbatim("tmp");
  }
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
