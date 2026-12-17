//===- GoInterfaceMethodsTests.cpp - Go interface method names ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The methods of a Go module's interface types, read from its type
/// metadata in both layouts of its module data: the itabs and types it
/// lists in slices, and the itabs laid out one after another.
///
//===----------------------------------------------------------------------===//

#include "GoRuntimeEHTestsDetail.h"
#include "gtest/gtest.h"

#include "neverd/loader/Go/GoInterfaceMethods.h"

#include <cstring>

using namespace neverd;
using namespace neverd::go_eh_test;

namespace {

/// Where the module data and the type metadata go in the data segment.
constexpr va_t kModuleData = kDataVA + 0x100;
constexpr va_t kTextSections = kDataVA + 0x800;
constexpr va_t kTypes = kDataVA + 0x1000;
constexpr va_t kGoFunc = kDataVA + 0x6000;
constexpr unsigned kTextSectionMapWord = 40;

/// A module whose `types` holds `main.Shape`, an interface of two methods,
/// and an itab for it, in the layout \p LaidOut says.
struct ShapeModule {
  GoTestImage T;
  explicit ShapeModule(bool LaidOut) {
    auto Word = [&](va_t VA, uint64_t Value) { write(VA, &Value, 8); };
    auto Word32 = [&](va_t VA, uint32_t Value) { write(VA, &Value, 4); };
    // internal/abi.Name: a flags byte, a varint length, the bytes.
    auto Name = [&](va_t VA, const std::string &Text) {
      uint8_t Head[2] = {0, static_cast<uint8_t>(Text.size())};
      write(VA, Head, 2);
      write(VA + 2, Text.data(), Text.size());
    };
    // The names, from `types`.
    Name(kTypes + 0x10, "*main.Shape");
    Name(kTypes + 0x30, "Area");
    Name(kTypes + 0x40, "Perimeter");
    // The interface type: its flags (TFlagExtraStar), its kind, its name,
    // then its package path and its methods.
    const va_t Shape = kTypes + 0x100;
    uint8_t Flags = 1 << 1, Kind = 20;
    write(Shape + 20, &Flags, 1);
    write(Shape + 23, &Kind, 1);
    Word32(Shape + 40, 0x10);
    const va_t Methods = kTypes + 0x200;
    Word(Shape + 56, Methods);
    Word(Shape + 64, 2);
    Word(Shape + 72, 2);
    Word32(Methods, 0x30);
    Word32(Methods + 8, 0x40);
    // An itab for it, with both methods' code.
    const va_t Itab = kTypes + 0x300;
    Word(Itab, Shape);
    Word(Itab + 24, kTextVA + 0x10);
    Word(Itab + 32, kTextVA + 0x20);
    // The module data: one text section, the landmark.
    Word(kTextSections, 0);
    Word(kTextSections + 8, 0x1000);
    Word(kTextSections + 16, kTextVA);
    const auto Field = [&](unsigned Index, uint64_t Value) {
      Word(kModuleData + 8 * Index, Value);
    };
    Field(kTextSectionMapWord, kTextSections);
    Field(kTextSectionMapWord + 1, 1);
    Field(kTextSectionMapWord + 2, 1);
    if (LaidOut) {
      Field(kTextSectionMapWord - 8, kTypes);
      Field(kTextSectionMapWord - 7, 0x300);
      Field(kTextSectionMapWord - 6, kTypes + 0x400);
      Field(kTextSectionMapWord - 5, 0x300);
      Field(kTextSectionMapWord - 4, 40);
      Field(kTextSectionMapWord - 2, kGoFunc);
    } else {
      Field(kTextSectionMapWord - 4, kTypes);
      Field(kTextSectionMapWord - 3, kTypes + 0x400);
      Field(kTextSectionMapWord - 1, kGoFunc);
      // typelinks: the interface, as an offset from `types`; itablinks.
      const va_t TypeLinks = kTypes + 0x500, ItabLinks = kTypes + 0x600;
      Word32(TypeLinks, 0x100);
      Field(kTextSectionMapWord + 3, TypeLinks);
      Field(kTextSectionMapWord + 4, 1);
      Field(kTextSectionMapWord + 5, 1);
      Word(ItabLinks, Itab);
      Field(kTextSectionMapWord + 6, ItabLinks);
      Field(kTextSectionMapWord + 7, 1);
      Field(kTextSectionMapWord + 8, 1);
    }
    GoModuleInfo Module;
    Module.PclnTabVersion = "go1.20";
    Module.ModuleDataVA = kModuleData;
    Module.GoFuncBase = kGoFunc;
    T.Img.ExceptionMetadata.GoModule = std::move(Module);
  }

  void write(va_t VA, const void *Bytes, size_t Count) {
    Segment &Data = T.Img.Segments[1];
    std::memcpy(Data.Data.data() + (VA - Data.VA), Bytes, Count);
  }
};

} // namespace

TEST(GoInterfaceMethods, ReadsAnInterfaceFromItsItabsInEitherLayout) {
  for (bool LaidOut : {true, false}) {
    SCOPED_TRACE(LaidOut);
    const ShapeModule M(LaidOut);
    const auto Methods = goInterfaceMethods(M.T.Img);
    ASSERT_EQ(Methods.size(), 1u);
    const auto Shape = Methods.find("main.Shape");
    ASSERT_NE(Shape, Methods.end());
    EXPECT_EQ(Shape->second, (std::vector<std::string>{"Area", "Perimeter"}));
  }
}

TEST(GoInterfaceMethods, NamesNothingWhereTheModuleDataDoesNotSay) {
  // A funcdata base at neither place leaves the layout unknown.
  {
    ShapeModule M(true);
    M.T.Img.ExceptionMetadata.GoModule->GoFuncBase = kGoFunc + 8;
    EXPECT_TRUE(goInterfaceMethods(M.T.Img).empty());
  }
  // Nor does Go before 1.18 say where `types` is.
  {
    ShapeModule M(false);
    M.T.Img.ExceptionMetadata.GoModule->PclnTabVersion = "go1.16";
    EXPECT_TRUE(goInterfaceMethods(M.T.Img).empty());
  }
  // An itab region that runs past the types does not decode.
  {
    ShapeModule M(true);
    const uint64_t Huge = 0x10000;
    M.write(kModuleData + 8 * (kTextSectionMapWord - 4), &Huge, 8);
    EXPECT_TRUE(goInterfaceMethods(M.T.Img).empty());
  }
}
