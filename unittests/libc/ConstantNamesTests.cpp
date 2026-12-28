//===- ConstantNamesTests.cpp - Names in constant tables ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/Common.h"
#include "neverd/libc/LibCMath.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCStdio.h"
#include "neverd/libc/LibCStdlib.h"
#include "neverd/libc/LibCString.h"
#include "neverd/support/ConstantNames.h"

#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <string_view>
#include <vector>

using namespace neverd;
using namespace neverd::libc;

namespace {
struct NamedRow {
  std::string_view Name;
  int Value;
};
constexpr NamedRow kRows[] = {
    {"alpha", 1}, {"beta", 2}, {"alpha", 3}, {"", 4}, {"alph", 5}};
constexpr auto kRowNames = constantNames<kRows>();
constexpr auto kRowValues =
    constantColumn<kRows>([](const NamedRow &Row) { return Row.Value; });
// Lookup is a constant expression as well.
static_assert(kRowNames.find("beta") == 1);

constexpr auto kJoined =
    joinedRows(std::to_array<NamedRow>({{"gamma", 6}}),
               std::to_array<NamedRow>({{"beta", 7}, {"gamma", 8}}));

/// A name as the tables that ignore leading underscores keep it.
std::string bare(std::string_view Name) {
  return stripLeadingUnderscores(Name).str();
}
} // namespace

TEST(ConstantNames, ANameFindsTheFirstRowThatHasIt) {
  ASSERT_EQ(kRowNames.size(), 5u);
  EXPECT_EQ(kRowNames.find("alpha"), 0u);
  EXPECT_EQ(kRowNames.find("beta"), 1u);
  EXPECT_EQ(kRowNames.find(""), 3u);
  EXPECT_EQ(kRowNames.find("alph"), 4u);
  EXPECT_EQ(kRowNames.at(2), "alpha");
  EXPECT_EQ(kRowValues[kRowNames.find("alph")], 5);
}

TEST(ConstantNames, AnUnknownNameFindsNoRow) {
  for (const char *Name : {"alp", "alphabet", "Alpha", "beta ", "gamma"}) {
    EXPECT_FALSE(kRowNames.contains(Name)) << Name;
    EXPECT_EQ(kRowNames.find(Name), kRowNames.size()) << Name;
  }
}

TEST(ConstantNames, JoinedRowsKeepTheirOrder) {
  constexpr auto Names = constantNames<kJoined>();
  EXPECT_EQ(Names.find("gamma"), 0u);
  EXPECT_EQ(Names.find("beta"), 1u);
  EXPECT_EQ(Names.at(2), "gamma");
}

// The tables of libc routines, each asked for every name it lists. What a
// lookup has to give is gathered from the same rows into a map here.

TEST(LibCConstantTables, EveryListedRoutineHasItsHeader) {
  const auto Check = [](const auto &Names, const char *Header) {
    for (const std::string_view Name : Names) {
      EXPECT_TRUE(isKnownFunction(Name)) << Name;
      EXPECT_STREQ(headerFor(Name), Header) << Name;
    }
  };
  Check(kMathFunctions, "math.h");
  Check(kStdioFunctions, "stdio.h");
  Check(kStdlibFunctions, "stdlib.h");
  Check(kStringFunctions, "string.h");
}

TEST(LibCConstantTables, EveryStringParameterIsFound) {
  std::map<std::string, unsigned> Masks;
#define LIBC_STRING_PARAM(Name, Index) Masks[bare(Name)] |= 1u << (Index);
#include "neverd/libc/LibCStringParams.inc"
#undef LIBC_STRING_PARAM
  for (const auto &[Name, Mask] : Masks) {
    EXPECT_EQ(cStringParameters(Name), Mask) << Name;
    EXPECT_EQ(cStringParameters("_" + Name), Mask) << Name;
    for (unsigned Index = 0; Index < 9; ++Index)
      EXPECT_EQ(isCStringParameter(Name, Index), (Mask >> Index & 1) != 0)
          << Name << ' ' << Index;
  }
  EXPECT_EQ(cStringParameters("no_such_routine"), 0u);
}

TEST(LibCConstantTables, EveryObjectPointerParameterIsFound) {
  std::map<std::string, uint64_t> Masks;
#define LIBC_OBJECT_POINTER_PARAM(Name, Index)                                 \
  Masks[bare(Name)] |= uint64_t(1) << (Index);
#include "neverd/libc/LibCObjectPointerParams.inc"
#undef LIBC_OBJECT_POINTER_PARAM
  for (const auto &[Name, Mask] : Masks)
    for (unsigned Index = 0; Index < 65; ++Index)
      EXPECT_EQ(isObjectPointerParameter(Name, Index, LibCVariant::GNU),
                Index < 64 && (Mask >> Index & 1))
          << Name << ' ' << Index;
}

TEST(LibCConstantTables, EveryRoutineHasItsParameterShapes) {
  std::map<std::string, std::string> Shapes;
#define LIBC_PARAMETER_SHAPES(Name, Text) Shapes.emplace(bare(Name), Text);
#include "neverd/libc/LibCParameterShapes.inc"
#undef LIBC_PARAMETER_SHAPES
  for (const auto &[Name, Text] : Shapes) {
    EXPECT_EQ(libcParameterShapes(Name, LibCVariant::GNU), Text) << Name;
    EXPECT_EQ(libcParameterShapes(Name, LibCVariant::Darwin), "") << Name;
  }
  EXPECT_EQ(libcParameterShapes("no_such_routine", LibCVariant::GNU), "");
}

TEST(LibCConstantTables, EveryWindowsKernelRoutineHasItsFirstPrototype) {
  std::map<std::string, std::vector<uint8_t>> Widths;
#define ND_WINDOWS_DISPATCH_THUNK(Name)
#define ND_WINDOWS_PROTO(Name, ...)                                            \
  Widths.emplace(Name, std::vector<uint8_t>{__VA_ARGS__});
#include "neverd/libc/WindowsKernelRoutines.inc"
#undef ND_WINDOWS_PROTO
#undef ND_WINDOWS_DISPATCH_THUNK
  for (const auto &[Name, Expected] : Widths) {
    const WindowsKernelPrototype *Found = windowsKernelPrototype(Name);
    ASSERT_NE(Found, nullptr) << Name;
    EXPECT_EQ(Found, windowsKernelPrototype("_" + Name)) << Name;
    EXPECT_EQ(std::vector<uint8_t>(Found->ArgWidths.begin(),
                                   Found->ArgWidths.begin() + Found->ArgCount),
              Expected)
        << Name;
  }
  EXPECT_EQ(windowsKernelPrototype("NoSuchRoutine"), nullptr);
}

TEST(LibCConstantTables, EveryVariadicRoutineHasItsForm) {
  unsigned Rows = 0;
  const auto Check = [&](const char *Routine, const char *Form) {
    ++Rows;
    const LibCVariadicForward *Forward = libcVariadicForward(Routine);
    ASSERT_NE(Forward, nullptr) << Routine;
    EXPECT_EQ(Forward->Name, Routine);
    EXPECT_EQ(Forward->Target, Form) << Routine;
  };
#define LIBC_VA_LIST_FORM(Routine, ReturnType, TypeHeader, Form, ...)          \
  Check(Routine, Form);
#define LIBC_BOUNDED_VARARGS(Routine, ...) Check(Routine, Routine);
#define LIBC_ELF_BOUNDED_VARARGS(Routine, ...) Check(Routine, Routine);
#define LIBC_SENTINEL_VARARGS(Routine, ReturnType, TypeHeader, Vector, ...)    \
  Check(Routine, Vector);
#include "neverd/libc/LibCVariadicForwards.inc"
  EXPECT_GT(Rows, 0u);
  EXPECT_EQ(libcVariadicForward("no_such_routine"), nullptr);
}
