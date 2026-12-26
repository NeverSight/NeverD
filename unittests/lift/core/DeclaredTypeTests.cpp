//===- DeclaredTypeTests.cpp - Two readings of one declared type ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tests when two type graphs are readings of the same declared C type.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/DeclaredType.h"
#include "neverd/ir/SourceABI.h"

#include <initializer_list>
#include <string>
#include <utility>

namespace {
using namespace neverd;

/// A pointer of \p Bytes to \p Pointee, in a graph of its own.
TypeRef pointer(TypeRef Pointee, uint16_t Bytes) {
  TypeRef Pointer = NdType::makePtr(std::move(Pointee));
  Pointer->Size = Bytes;
  return Pointer;
}

/// A reading of `struct Name` that has been given \p Members, four bytes
/// each, as a display does the first time it shows one.
TypeRef record(const std::string &Name, uint16_t Size,
               std::initializer_list<int64_t> Members = {}) {
  TypeRef Record = NdType::makeNamedRecord(Name, Size);
  for (const int64_t Offset : Members) {
    Record->FieldDisplayNames.push_back("m" + std::to_string(Offset));
    Record->FieldDisplayOffsets.push_back(Offset);
    Record->FieldDisplayTypes.push_back(NdType::makeInt(4));
  }
  return Record;
}

TEST(DeclaredType, PointersOfEveryWidthCompareByWhatTheyPointTo) {
  for (const uint16_t Bytes : {2, 4, 8}) {
    SCOPED_TRACE(Bytes);
    const auto Read = [&] { return pointer(record("Device", 16), Bytes); };
    const TypeRef Once = Read();
    EXPECT_TRUE(sameDeclaredType(Once, Once));
    EXPECT_TRUE(sameDeclaredType(Once, Read()));
    EXPECT_TRUE(sameDeclaredType(pointer(Once, Bytes), pointer(Read(), Bytes)));
    EXPECT_FALSE(sameDeclaredType(Once, pointer(Once, Bytes)));
    EXPECT_FALSE(sameDeclaredType(Once, pointer(record("Driver", 16), Bytes)));
    EXPECT_FALSE(sameDeclaredType(Once, pointer(record("Device", 24), Bytes)));
    EXPECT_FALSE(sameDeclaredType(Once, pointer(NdType::makeInt(4), Bytes)));
  }
  // The width belongs to the target, and two targets share no declaration.
  EXPECT_FALSE(sameDeclaredType(pointer(NdType::makeInt(4), 4),
                                pointer(NdType::makeInt(4), 8)));
}

// The comparison the calls use answers nothing for these, which is why a
// reading's identity must not decide in its place.
TEST(DeclaredType, ANarrowPointerIsNoValueTheCallABIDescribes) {
  const TypeRef Left = pointer(NdType::makeInt(4), 4);
  const TypeRef Right = pointer(NdType::makeInt(4), 4);
  EXPECT_FALSE(equalSourceTypes(Left, Right));
  EXPECT_TRUE(sameDeclaredType(Left, Right));
}

TEST(DeclaredType, ARecordKeepsItsTypeWhenItIsGivenItsMembers) {
  const TypeRef Bare = record("Device", 16);
  const TypeRef Shown = record("Device", 16, {0, 4, 8});
  EXPECT_TRUE(sameDeclaredType(Bare, Shown));
  EXPECT_TRUE(sameDeclaredType(Shown, Bare));
  EXPECT_TRUE(sameDeclaredType(Shown, record("Device", 16, {0, 4, 8})));
  // Units may define two records of one name.
  EXPECT_FALSE(sameDeclaredType(Shown, record("Device", 16, {0, 8})));

  // The members of an unnamed one are all it has.
  EXPECT_TRUE(sameDeclaredType(record("", 8, {0, 4}), record("", 8, {0, 4})));
  EXPECT_FALSE(sameDeclaredType(record("", 8, {0, 4}), record("", 8, {0})));
  TypeRef Renamed = record("", 8, {0, 4});
  Renamed->FieldDisplayNames[1] = "other";
  EXPECT_FALSE(sameDeclaredType(record("", 8, {0, 4}), Renamed));
}

TEST(DeclaredType, ARecordThatLeadsBackToItselfHasAnAnswer) {
  const auto Read = [](const std::string &Name) {
    TypeRef Node = record(Name, 8, {0, 4});
    Node->FieldDisplayTypes[0] = pointer(Node, 4);
    return Node;
  };
  const TypeRef Left = Read("Node"), Right = Read("Node");
  EXPECT_TRUE(sameDeclaredType(Left, Right));
  EXPECT_TRUE(sameDeclaredType(pointer(Left, 4), pointer(Right, 4)));

  // Break the cycles, which would keep the graphs alive.
  for (const TypeRef &Node : {Left, Right})
    Node->FieldDisplayTypes[0] = nullptr;
}

// Without a name to stand for a record, each of its members would be followed
// back to it, and each of those again: the work must not multiply.
TEST(DeclaredType, ManyWaysBackToAnUnnamedRecordAreFollowedOnce) {
  const auto Read = [](TypeRef Last) {
    TypeRef Hub = record("", 128);
    for (int64_t Way = 0; Way < 32; ++Way) {
      Hub->FieldDisplayNames.push_back("m" + std::to_string(Way));
      Hub->FieldDisplayOffsets.push_back(Way * 4);
      Hub->FieldDisplayTypes.push_back(
          pointer(NdType::makeFunc(NdType::makeVoid(), {Hub, Hub}), 4));
    }
    Hub->FieldDisplayTypes.back() = pointer(std::move(Last), 4);
    return Hub;
  };
  const TypeRef Left = Read(NdType::makeInt(4)),
                Right = Read(NdType::makeInt(4)),
                Other = Read(NdType::makeInt(2));
  EXPECT_TRUE(sameDeclaredType(Left, Right));
  EXPECT_FALSE(sameDeclaredType(Left, Other));
  for (const TypeRef &Hub : {Left, Right, Other})
    Hub->FieldDisplayTypes.clear();
}

TEST(DeclaredType, ScalarsArraysAndFunctionsCompareInFull) {
  EXPECT_FALSE(sameDeclaredType(nullptr, nullptr));
  EXPECT_FALSE(sameDeclaredType(NdType::makeInt(4), nullptr));
  EXPECT_TRUE(sameDeclaredType(NdType::makeInt(4), NdType::makeInt(4)));
  EXPECT_FALSE(sameDeclaredType(NdType::makeInt(4), NdType::makeInt(4, false)));
  EXPECT_FALSE(sameDeclaredType(NdType::makeInt(4), NdType::makeFloat(4)));

  // A typedef of a scalar is that scalar, behind a pointer of any width too.
  TypeRef Alias = NdType::makeInt(4, false);
  Alias->SourceName = "refcount_t";
  for (const uint16_t Bytes : {4, 8})
    EXPECT_TRUE(sameDeclaredType(pointer(Alias, Bytes),
                                 pointer(NdType::makeInt(4, false), Bytes)));

  const auto Cells = [](uint32_t Count) {
    return NdType::makeArray(pointer(record("Device", 16), 4), Count, 16);
  };
  EXPECT_TRUE(sameDeclaredType(Cells(3), Cells(3)));
  EXPECT_FALSE(sameDeclaredType(Cells(3), Cells(4)));

  const auto Handler = [](uint16_t Width, bool Variadic) {
    return pointer(NdType::makeFunc(NdType::makeVoid(),
                                    {pointer(record("Device", 16), 4),
                                     NdType::makeInt(Width)},
                                    types::CallingConvention::Unspecified,
                                    Variadic),
                   4);
  };
  EXPECT_TRUE(sameDeclaredType(Handler(4, false), Handler(4, false)));
  EXPECT_FALSE(sameDeclaredType(Handler(4, false), Handler(2, false)));
  EXPECT_FALSE(sameDeclaredType(Handler(4, false), Handler(4, true)));
}

} // namespace
